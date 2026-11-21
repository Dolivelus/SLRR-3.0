// Host implementations for the system-level natives: threads, directory
// enumeration, the rest of java.io.File, java.lang.System, java.lang.Object,
// GameType callbacks and SfxTable.
//
// Chosen by measured demand rather than by guessing. tools/natrank.py counts,
// across all 1,692 shipped .class files, how many distinct classes reference
// each native. Only 195 of the 355 declared natives are referenced by any
// shipped script at all, and java.lang.Thread alone is referenced by 50 - the
// best ratio of unblocked script to work in the whole table.
//
// Registered after natives_core.cpp, so these override the generated defaults.
#include "vm.h"
#include "hostinput.h"
#include "ground.h"
#include "node.h"
#include "rpk.h"
#include "audio.h"
#include "vmsched.h"

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <deque>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include "compat_dirent.h"
#include <fnmatch.h>
#include <sys/stat.h>
#endif

namespace slrr {

HostClock  gHostClock;
HostLoader gHostLoader;
float      gHostMeasure = 1000.f;


// ---------------------------------------------------------------- helpers

template <typename T>
static T* sysPayload(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    return self.o->get<T>();
}

template <typename T>
static T* sysEnsure(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    T* p = self.o->get<T>();
    if (!p) {
        auto np = std::make_shared<T>();
        p = np.get();
        self.o->attach(np);
    }
    return p;
}

// ------------------------------------------------------------ threads
//
// Backed by the cooperative scheduler in sched.cpp: each script thread gets a
// real OS thread (and therefore its own interpreter stack), and a baton makes
// exactly one of them run at a time. That gives suspendable frames without
// touching exec().
//
// This replaces an earlier run-to-completion implementation, which could not
// support the shipped scripts' actual pattern. GameLogic's time refresher is
//
//     timeRefresher = new Thread( this, "Game time refresher" );
//     timeRefresher.start();
//     ...
//     public static void run() { while(1) { timeRefresher.wait(); ... } }
//
// - a thread that blocks forever on wait() and is woken by notify() from the
// timer handler, and stopped from outside in finalize(). Run-to-completion
// would hang on the first wait(); stop() was recorded but not honoured.
//
// Note the entry point: the Thread is constructed with a Runnable *target*
// (GameLogic itself) and run() is **static**, so the entry resolves on the
// target's class, not on the Thread subclass.

struct ThreadState : NativePayload {
    std::string entry = "run";
    std::string name;
    int  taskId = 0;          // scheduler id, 0 until started
    bool started = false;
    bool daemon = false;
    int  priority = 0;
};

// The `target` field Thread's constructors assign. Read by name because the
// slot index depends on the linked layout.
static Obj* threadTarget(VM&, Value self) {
    if (self.t != VT::Obj || !self.o || !self.o->cls) return nullptr;
    auto it = self.o->cls->fieldSlot.find("target");
    if (it == self.o->cls->fieldSlot.end()) return nullptr;
    int slot = it->second;
    if (slot < 0 || slot >= (int)self.o->fields.size()) return nullptr;
    const Value& t = self.o->fields[slot];
    return (t.t == VT::Obj) ? t.o : nullptr;
}

static void installThread(VM& vm) {
    vm.registerNative("java.lang.Thread.init(Ljava.lang.String;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            ThreadState* t = sysEnsure<ThreadState>(self);
            if (t && !a.empty() && a[0].s) t->name = *a[0].s;
            return Value::nil();
        });

    vm.registerNative("java.lang.Thread.start()V",
        [](VM& v, Value self, std::vector<Value>&) {
            ThreadState* t = sysEnsure<ThreadState>(self);
            if (!t || t->started || self.t != VT::Obj || !self.o)
                return Value::nil();
            t->started = true;
            t->taskId = schedOf(v).spawn(self.o, threadTarget(v, self),
                                         t->entry, t->name);
            return Value::nil();
        });

    // Static in Thread.class, so `self` may be nil; the scheduler knows which
    // task is calling from its thread-local.
    vm.registerNative("java.lang.Thread.sleep(F)V",
        [](VM& v, Value, std::vector<Value>& a) {
            // `static native void sleep( float millisec )` - MILLIseconds,
            // and every call in the corpus agrees (sleep(300), 4000 "Wait
            // 4s", 40*TimX "0.04s"). Taken as seconds, LoadingScreen's
            // 300 ms poll slept five minutes and every loading screen in
            // the career stayed up over the state it was covering.
            float ms = a.empty() ? 0.f : a[0].asF();
            schedOf(v).taskSleep(ms * 0.001f);
            return Value::nil();
        });

    vm.registerNative("java.lang.Thread.stop()V",
        [](VM& v, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            if (t && t->taskId) {
                schedOf(v).requestStop(t->taskId);
                // A thread stopping ITSELF ends here. GameType's async loop
                // does exactly that on MC_SYS_TERMINATE - t.stop(); t = null;
                // mp = null; "it never gets past this" - and carried on, it
                // went round `while(1) { mp.wait(); ... }` on a null port,
                // which never parks: the whole game froze when a race ended.
                if (schedOf(v).currentId() == t->taskId) throw TaskKilled{};
            }
            return Value::nil();
        });
    vm.registerNative("java.lang.Thread.suspend()V",
        [](VM& v, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            if (t && t->taskId) schedOf(v).setSuspended(t->taskId, true);
            return Value::nil();
        });
    vm.registerNative("java.lang.Thread.resume()V",
        [](VM& v, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            if (t && t->taskId) schedOf(v).setSuspended(t->taskId, false);
            return Value::nil();
        });

    vm.registerNative("java.lang.Thread.isAlive()I",
        [](VM& v, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            if (!t || !t->started) return Value::ofInt(0);
            return Value::ofInt(schedOf(v).alive(t->taskId) ? 1 : 0);
        });

    vm.registerNative("java.lang.Thread.getCurrentThread()Ljava.lang.Thread;",
        [](VM& v, Value, std::vector<Value>&) {
            Obj* o = schedOf(v).currentSelf();
            return o ? Value::ofObj(o) : Value::nil();
        });

    vm.registerNative("java.lang.Thread.getPriority()I",
        [](VM&, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            return Value::ofInt(t ? t->priority : 0);
        });
    vm.registerNative("java.lang.Thread.setPriority(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            ThreadState* t = sysEnsure<ThreadState>(self);
            if (t && !a.empty()) t->priority = a[0].asI();
            return Value::nil();
        });

    vm.registerNative("java.lang.Thread.setDaemon(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            ThreadState* t = sysEnsure<ThreadState>(self);
            if (t) t->daemon = (!a.empty() && a[0].asI() != 0);
            return Value::nil();
        });
    vm.registerNative("java.lang.Thread.setPriority(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            ThreadState* t = sysEnsure<ThreadState>(self);
            if (t && !a.empty()) t->priority = a[0].asI();
            return Value::nil();
        });
    vm.registerNative("java.lang.Thread.getPriority()I",
        [](VM&, Value self, std::vector<Value>&) {
            ThreadState* t = sysPayload<ThreadState>(self);
            return Value::ofInt(t ? t->priority : 0);
        });
}

// ----------------------------------------------------- directory iteration
//
// first(pattern, flags) opens a search and returns the first match or null;
// next() walks it; close() releases it. The whole listing is collected up
// front so that deletions during the walk cannot invalidate the iterator.

struct FindState : NativePayload {
    std::vector<std::string> hits;
    size_t pos = 0;
};

static void splitPattern(const std::string& spec,
                         std::string& dir, std::string& pat) {
    size_t slash = spec.find_last_of("/\\");
    if (slash == std::string::npos) { dir = "."; pat = spec; }
    else { dir = spec.substr(0, slash); pat = spec.substr(slash + 1); }
    if (dir.empty()) dir = "/";
    if (pat.empty()) pat = "*";
}

// flags: bit 0 selects directories instead of files. Anything else is
// ignored rather than guessed at.
static void collect(const std::string& spec, int flags,
                    std::vector<std::string>& out) {
    std::string dir, pat;
    splitPattern(spec, dir, pat);
    dir = scriptPath(dir, false);
    if (getenv("SLRR_FILE_TRACE")) std::printf("[file] find %s -> dir %s pattern %s flags %d\n", spec.c_str(), dir.c_str(), pat.c_str(), flags);
    // FindFile.FILES_ONLY = 1, DIRS_ONLY = 2, FILES_DIRS = 3 (and 0 from the
    // one-argument first() means both). Bit 0 was read as "directories",
    // which is the wrong way round: FILES_ONLY listings came back as
    // folders and the career list, which asks for DIRS_ONLY, as nothing.
    const bool wantFiles = flags == 0 || (flags & 1) != 0;
    const bool wantDirs  = flags == 0 || (flags & 2) != 0;
#ifndef _WIN32
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != nullptr) {
        std::string nm = e->d_name;
        if (nm == "." || nm == "..") continue;
        if (fnmatch(pat.c_str(), nm.c_str(), 0) != 0) continue;
        struct stat st;
        std::string full = dir + "/" + nm;
        if (stat(full.c_str(), &st) != 0) continue;
        const bool isDir = S_ISDIR(st.st_mode);
        if (isDir ? !wantDirs : !wantFiles) continue;
        out.push_back(nm);
    }
    closedir(d);
#else
    WIN32_FIND_DATAA fd;
    std::string q = dir + "\\" + pat;
    HANDLE h = FindFirstFileA(q.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string nm = fd.cFileName;
        if (nm == "." || nm == "..") continue;
        const bool isDir =
            (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isDir ? !wantDirs : !wantFiles) continue;
        out.push_back(nm);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#endif
    std::sort(out.begin(), out.end());
}

static void installFindFile(VM& vm) {
    vm.registerNative(
        "java.io.FindFile.first(Ljava.lang.String;I)Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>& a) {
            FindState* f = sysEnsure<FindState>(self);
            if (!f) return Value::nil();
            f->hits.clear();
            f->pos = 0;
            if (!a.empty() && a[0].s)
                collect(*a[0].s, a.size() > 1 ? a[1].asI() : 0, f->hits);
            if (f->hits.empty()) return Value::nil();
            return Value::ofStr(v.intern(f->hits[f->pos++]));
        });

    vm.registerNative("java.io.FindFile.next()Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>&) {
            FindState* f = sysPayload<FindState>(self);
            if (!f || f->pos >= f->hits.size()) return Value::nil();
            return Value::ofStr(v.intern(f->hits[f->pos++]));
        });

    vm.registerNative("java.io.FindFile.close()V",
        [](VM&, Value self, std::vector<Value>&) {
            FindState* f = sysPayload<FindState>(self);
            if (f) { f->hits.clear(); f->pos = 0; }
            return Value::nil();
        });
}

// --------------------------------------------------- the rest of java.io.File
//
// The string format is NOT guessed. Disassembling write(String) at 0x00485FD0
// shows `repnz scasb` with ecx=-1 then `not ecx`, which yields strlen+1, and
// that count is written as a u32 followed by exactly that many bytes - so the
// stored length INCLUDES the terminating NUL. A null string writes a zero
// length and no payload, which is the case readString at 0x00486060 tests for
// with `test eax,eax; je`.

// natives_core.cpp owns FileState; reach its FILE* through the same slot by
// asking the VM for the handle it already attached.
FILE* coreFileHandle(Value self);        // defined in natives_core.cpp

static void installFileRest(VM& vm) {
    vm.registerNative("java.io.File.readString()Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>&) {
            FILE* fp = coreFileHandle(self);
            if (!fp) return Value::nil();
            uint32_t len = 0;
            if (std::fread(&len, 4, 1, fp) != 1 || len == 0)
                return Value::nil();
            if (len > (1u << 24)) return Value::nil();   // refuse absurd claims
            std::string buf(len, '\0');
            if (std::fread(&buf[0], 1, len, fp) != len) return Value::nil();
            // The stored count includes the NUL, so trim at the first one.
            size_t z = buf.find('\0');
            if (z != std::string::npos) buf.resize(z);
            return Value::ofStr(v.intern(buf));
        });

    vm.registerNative("java.io.File.write(Ljava.lang.String;)I",
        [](VM&, Value self, std::vector<Value>& a) {
            FILE* fp = coreFileHandle(self);
            if (!fp) return Value::ofInt(0);
            if (a.empty() || !a[0].s) {
                uint32_t z = 0;
                std::fwrite(&z, 4, 1, fp);
                return Value::ofInt(0);
            }
            const std::string& s = *a[0].s;
            uint32_t len = static_cast<uint32_t>(s.size() + 1);
            std::fwrite(&len, 4, 1, fp);
            size_t n = std::fwrite(s.c_str(), 1, len, fp);
            return Value::ofInt(static_cast<int32_t>(n));
        });

    vm.registerNative("java.io.File.copy(Ljava.lang.String;Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2 || !a[0].s || !a[1].s) return Value::ofInt(0);
            FILE* in = std::fopen(scriptPath(*a[0].s, false).c_str(), "rb");
            if (!in) return Value::ofInt(0);
            FILE* out = std::fopen(scriptPath(*a[1].s, true).c_str(), "wb");
            if (!out) { std::fclose(in); return Value::ofInt(0); }
            char buf[16384];
            size_t n;
            bool ok = true;
            while ((n = std::fread(buf, 1, sizeof buf, in)) > 0)
                if (std::fwrite(buf, 1, n, out) != n) { ok = false; break; }
            if (std::ferror(in)) ok = false;
            std::fclose(in);
            if (std::fclose(out) != 0) ok = false;
            return Value::ofInt(ok ? 1 : 0);
        });

    // The engine splits a file's 64-bit modification time into two halves a
    // script can compare. The epoch differs between platforms, so these are
    // only meaningful against each other - which is all the scripts use them
    // for.
    auto mtime = [](const std::string& p) -> uint64_t {
#ifndef _WIN32
        struct stat st;
        if (stat(p.c_str(), &st) != 0) return 0;
        return static_cast<uint64_t>(st.st_mtime);
#else
        WIN32_FILE_ATTRIBUTE_DATA d;
        if (!GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &d))
            return 0;
        return (static_cast<uint64_t>(d.ftLastWriteTime.dwHighDateTime) << 32)
             | d.ftLastWriteTime.dwLowDateTime;
#endif
    };
    vm.registerNative("java.io.File.TimeHigh(Ljava.lang.String;)I",
        [mtime](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            return Value::ofInt(static_cast<int32_t>(mtime(scriptPath(*a[0].s, false)) >> 32));
        });
    vm.registerNative("java.io.File.TimeLow(Ljava.lang.String;)I",
        [mtime](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            return Value::ofInt(
                static_cast<int32_t>(mtime(scriptPath(*a[0].s, false)) & 0xFFFFFFFFu));
        });
}

// ------------------------------------------------------- resource id fixups
//
// A resource id is a packed u32: (pack << 16) | entry. readResID at
// 0x00485EA0 does not return the stored value - it remaps it through one of
// two fixup tables the File object carries, chosen by the high half:
//
//   high half not 0x0000 and not 0xFFFF   a cross-pack reference.
//       Table at file+0x14, keyed by the PACK half. The result is
//       (mapped_pack << 16) | (entry unchanged).
//
//   high half 0x0000 or 0xFFFF            a local reference.
//       Table at file+0x34, keyed by the LOW 16 bits. The result is the
//       node's whole stored id, not a half of one.
//
//   no match in either                    logs "ERROR! Unsaved resource!"
//                                         and returns 0.
//
// Both are singly-linked lists: +0x04 next, +0x0C key, +0x10 the mapped pack,
// +0x1C the mapped id. The error string is what settles their purpose: they
// are written at save time, so a miss means a resource was referenced but
// never written into the file.
//
// This is the mechanism that makes packs relocatable - a .rpk can load at a
// different pack index than it was authored at, because the pack half gets
// rewritten on the way in while the entry half passes through untouched.
//
// With no tables loaded, the host passes ids through unchanged rather than
// reporting every one as unsaved: a pass-through is what a freshly authored
// file means, and erroring would make every read look broken.

struct ResFixups {
    std::vector<std::pair<uint16_t, uint16_t>> packMap;   // file+0x14
    std::vector<std::pair<uint16_t, uint32_t>> localMap;  // file+0x34
};
static ResFixups gFixups;

uint32_t remapResID(uint32_t raw) {
    if (raw == 0) return 0;
    const uint16_t hi = static_cast<uint16_t>(raw >> 16);
    const uint16_t lo = static_cast<uint16_t>(raw & 0xFFFF);
    if (hi != 0x0000 && hi != 0xFFFF) {
        for (const auto& e : gFixups.packMap)
            if (e.first == hi)
                return (static_cast<uint32_t>(e.second) << 16) | lo;
        return gFixups.packMap.empty() ? raw : 0;
    }
    for (const auto& e : gFixups.localMap)
        if (e.first == lo) return e.second;
    return gFixups.localMap.empty() ? raw : 0;
}

static void installResID(VM& vm) {
    vm.registerNative("java.io.File.readResID()I",
        [](VM&, Value self, std::vector<Value>&) {
            FILE* fp = coreFileHandle(self);
            if (!fp) return Value::ofInt(0);
            uint32_t raw = 0;
            if (std::fread(&raw, 4, 1, fp) != 1) return Value::ofInt(0);
            return Value::ofInt(static_cast<int32_t>(remapResID(raw)));
        });
}

// ------------------------------------------------ the rest of java.lang.System

static bool gExitRequested = false;
bool gameExitRequested() { return gExitRequested; }

static void installSystemRest(VM& vm) {
    // The game is over: GameLogic.changeActiveSection(null) ends in exit(),
    // and Bot's fatal errors exit with a message. The host's loop sees the
    // flag and closes (a windowed game; a scripted run keeps its frames).
    vm.registerNative("java.lang.System.exit()V",
        [](VM&, Value, std::vector<Value>&) {
            std::printf("[System.exit]\n");
            gExitRequested = true;
            return Value::nil();
        });
    vm.registerNative("java.lang.System.exit(Ljava.lang.String;)V",
        [](VM&, Value, std::vector<Value>& a) {
            std::printf("[System.exit] %s\n",
                        (!a.empty() && a[0].s) ? a[0].s->c_str() : "");
            gExitRequested = true;
            return Value::nil();
        });

    // analyze() is the engine's debug dump. Printing the value is the whole
    // of its observable behaviour from script.
    vm.registerNative("java.lang.System.analyze(F)V",
        [](VM&, Value, std::vector<Value>& a) {
            std::printf("[analyze] %g\n", a.empty() ? 0.0 : (double)a[0].asF());
            return Value::nil();
        });
    vm.registerNative("java.lang.System.analyze(I)V",
        [](VM&, Value, std::vector<Value>& a) {
            std::printf("[analyze] %d\n", a.empty() ? 0 : a[0].asI());
            return Value::nil();
        });
    vm.registerNative("java.lang.System.analyze(Ljava.lang.Object;)V",
        [](VM&, Value, std::vector<Value>& a) {
            const char* cn = "null";
            if (!a.empty() && a[0].t == VT::Obj && a[0].o && a[0].o->cls)
                cn = a[0].o->cls->name.c_str();
            std::printf("[analyze] %s\n", cn);
            return Value::nil();
        });

    vm.registerNative(
        "java.lang.System.arraycopy(Ljava.lang.Object;ILjava.lang.Object;II)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 5) return Value::nil();
            Arr* src = (a[0].t == VT::Arr) ? a[0].a : nullptr;
            Arr* dst = (a[2].t == VT::Arr) ? a[2].a : nullptr;
            if (!src || !dst) return Value::nil();
            int32_t so = a[1].asI(), dof = a[3].asI(), n = a[4].asI();
            if (n <= 0 || so < 0 || dof < 0) return Value::nil();
            // Clamp rather than trap: the engine has no exception mechanism
            // to surface an out-of-range copy through.
            if (so + n > (int32_t)src->v.size())
                n = (int32_t)src->v.size() - so;
            if (dof + n > (int32_t)dst->v.size())
                n = (int32_t)dst->v.size() - dof;
            if (n <= 0) return Value::nil();
            if (src == dst && dof > so)
                for (int32_t i = n - 1; i >= 0; i--) dst->v[dof+i] = src->v[so+i];
            else
                for (int32_t i = 0; i < n; i++) dst->v[dof+i] = src->v[so+i];
            return Value::nil();
        });

    // The background loader's busy flag (0x0047C3B0 reads renderer+0x106ED4).
    // The loader step (0x005378D0) sets it while its queue has work; once
    // the queue is empty it keeps a 32-sample moving sum of its idle time
    // (0x00765E8C, total at 0x00765F24) and clears the flag only when that
    // average passes a threshold - a debounce, so the flag does not flicker
    // between two requests. isLoadingReset (0x005378B0) refills the 32
    // samples from a config value, restarting the debounce;
    // LoadingScreen.track calls it, LoadingScreen.run waits for the flag to
    // drop. This host has no background loader - a resource is read when
    // it is asked for - so nothing is ever pending, and 0 is the truth.
    vm.registerNative("java.lang.System.isLoadingReset()V",
        [](VM&, Value, std::vector<Value>&) { gHostLoader.resets++; return Value::nil(); });
    // "Take the options from Config": the engine re-reads the statics the
    // options screens just wrote. It also owns the file - Config's
    // constructor loads save/game/options and its finalizer saves it, and
    // the engine makes the one Config there is. The host keeps the file
    // current here, so a change survives however the run ends.
    vm.registerNative("java.lang.System.getConfigOptions()V",
        [](VM& v, Value, std::vector<Value>&) {
            if (Class* cfg = v.find("java.util.Config"))
                if (Method* sm = v.resolve(cfg, "saveConfig", "(Ljava.lang.String;)I")) {
                    std::vector<Value> a{Value::ofStr(v.intern("save/game/options"))};
                    v.invoke(sm, Value::ofObj(v.alloc(cfg)), a);
                }
            return Value::nil();
        });
    // The exe's own body is `xor eax,eax; ret` (0x0047C070): it does nothing
    // either. Finalizers run when the collector frees an object.
    vm.registerNative("java.lang.System.runFinalization()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(0); });
    // The background loader's time slice (0x0047BF30): 0 gives it 0.1 s a
    // frame, anything else unlimited (and sets the "loading in front" flag).
    // Stored as the exe stores it; this host loads synchronously, so nothing
    // waits on the slice.
    vm.registerNative("java.lang.System.setLdPriority(I)V",
        [](VM&, Value, std::vector<Value>& a) {
            const int p = a.empty() ? 0 : a[0].asI();
            gHostLoader.slice = p == 0 ? 0.1f : -1.f;
            gHostLoader.front = p != 0;
            return Value::nil(); });
    // The length of the speed unit in metres (0x0047C4B0): OptionsDialog
    // passes 1600 for miles and 1000 for kilometres, Config.loadConfig the
    // saved choice. The exe scales its native speedometer by it; so does the
    // host's city HUD (hostSpeedUnit()).
    vm.registerNative("java.lang.System.setMeasure(F)V",
        [](VM&, Value, std::vector<Value>& a) {
            const float m = a.empty() ? 1000.f : a[0].asF();
            if (m > 1.f) gHostMeasure = m;
            return Value::nil(); });
    // The engine's clock (0x0047BFF0): seconds of the day, int(t) mod 86400,
    // and the flag that lights "_uvw" night materials (20:00-01:00 and
    // 05:00-07:00). Vehicles light up from 21:00 to 06:00. GameLogic calls it
    // from setTime and spendTime; the city reads the clock from here.
    vm.registerNative("java.lang.System.syncGameTime(F)V",
        [](VM&, Value, std::vector<Value>& a) {
            const float t = a.empty() ? 0.f : a[0].asF();
            long long secs = (long long)t % 86400;
            if (secs < 0) secs += 86400;     // idiv keeps the sign; a negative time is not the game's
            gHostClock.synced = true;
            gHostClock.secs = (int)secs;
            gHostClock.syncs++;
            const int e = (int)secs;
            gHostClock.nightMaterials = e >= 72000 || e < 3600 || (e >= 18000 && e < 25200);
            gHostClock.vehicleLights = e >= 75600 || e < 21600;
            return Value::nil(); });
    // The engine's compiler (0x00418EB0) over every .java under the folder
    // (OptionsDialog passes "."): each source compiles to its class in the
    // folder above its own, errors are printed and the rest carry on
    // (compiler.cpp; byte-identical to the engine's own output on all 126
    // shipped source/class pairs). Classes take effect when next loaded.
    // Answers the number of files that failed.
    vm.registerNative("java.lang.System.compileAll(Ljava.lang.String;)I",
        [](VM& v, Value, std::vector<Value>& a) {
            const std::string dir = a.empty() || !a[0].s ? std::string(".") : *a[0].s;
            return Value::ofInt(compileAllUnder(v, scriptPath(dir, false)));
        });
    // Open a pack and answer its id (0x00487BE0). The host opened every pack
    // at start, so this finds it (or opens it now) and gives the id that
    // `new GameRef(id << 16 | n)` resolves back into that pack.
    vm.registerNative("java.lang.System.openLib(Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            std::string name = *a[0].s;
            for (char& c : name) if (c == '\\') c = '/';
            const size_t sl = name.find_last_of('/');
            const std::string base = sl == std::string::npos ? name : name.substr(sl + 1);
            ResourceDB& db = resourceDB();
            const RpkPack* pk = db.pack(base);
            if (!pk) {
                const std::string path = scriptPath(name, false);
                if (db.loadPack(path, nullptr)) pk = db.pack(base);
            }
            if (!pk) return Value::ofInt(0);
            const auto& packs = db.packs();
            return Value::ofInt((int)(0x3000u + (uint32_t)(pk - &packs[0])));
        });
    vm.registerNative("java.lang.System.info(I)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            switch (a.empty() ? 0 : a[0].asI()) {
                case 0:  return Value::ofStr(v.intern("slrr_vm"));
                case 1:  return Value::ofStr(v.intern("x86-64"));
                default: return Value::ofStr(v.intern(""));
            }
        });
}

// ------------------------------------------------ the rest of java.lang.Object

static void installObjectRest(VM& vm) {
    // The engine moves the object between its collected list and its root
    // list (0x00408720 / 0x00408780, a flag, not a count). Here the
    // collector never frees a pinned object (gc.cpp).
    vm.registerNative("java.lang.Object.disableGC()V",
        [](VM&, Value s, std::vector<Value>&) { if (s.t == VT::Obj && s.o) s.o->gcPin = 1; return Value::nil(); });
    vm.registerNative("java.lang.Object.enableGC()V",
        [](VM&, Value s, std::vector<Value>&) { if (s.t == VT::Obj && s.o) s.o->gcPin = 0; return Value::nil(); });
    // Real now, against the scheduler. wait() parks the calling task on this
    // object as a monitor; notify() makes one waiter runnable again. This is
    // the pair GameLogic's time refresher is built on, so leaving them as
    // no-ops meant that thread spun its `while(1)` forever instead of
    // blocking - which is why it could not be run at all before.
    vm.registerNative("java.lang.Object.wait()V",
        [](VM& v, Value self, std::vector<Value>&) {
            schedOf(v).taskWait(self.t == VT::Obj ? self.o : nullptr);
            return Value::nil();
        });
    vm.registerNative("java.lang.Object.notify()V",
        [](VM& v, Value self, std::vector<Value>&) {
            schedOf(v).notifyOn(self.t == VT::Obj ? self.o : nullptr, false);
            return Value::nil();
        });
    vm.registerNative("java.lang.Object.notifyAll()V",
        [](VM& v, Value self, std::vector<Value>&) {
            schedOf(v).notifyOn(self.t == VT::Obj ? self.o : nullptr, true);
            return Value::nil();
        });

    vm.registerNative("java.lang.Object.hashCode()I",
        [](VM&, Value self, std::vector<Value>&) {
            // Identity hash. Fold the pointer so it survives being stored in
            // a signed 32-bit script int.
            uintptr_t p = reinterpret_cast<uintptr_t>(self.o);
            uint32_t h = static_cast<uint32_t>(p ^ (p >> 32));
            return Value::ofInt(static_cast<int32_t>(h & 0x7FFFFFFF));
        });
    vm.registerNative("java.lang.Object.toString()Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>&) {
            char buf[128];
            const char* cn = (self.t == VT::Obj && self.o && self.o->cls)
                           ? self.o->cls->name.c_str() : "null";
            std::snprintf(buf, sizeof buf, "%s@%p", cn, (void*)self.o);
            return Value::ofStr(v.intern(buf));
        });
}

// --------------------------------------------------------------- GameType
//
// Timers, per-frame hooks and the dispatcher that fires them. Previously these
// natives only recorded registrations and nothing ever fired, which left the
// host unable to run any script whose logic hangs off the game loop - which is
// most of it.
//
// The engine calls back into script through a small set of entry points, all
// declared by GameType.class:
//
//   handleEvent(GameRef, int event, int param)   discrete events, incl. timers
//   control(float), drive(float), animate(float) per-frame, gated by hooks
//
// The EVENT_* mask values are NOT invented here. No script class declares
// them; they are static finals on java.util.resource.GameRef with initialiser
// trees, so the host reads them out of the corpus after running that class's
// static init. If the lookup fails the dispatcher reports it rather than
// guessing a bit layout.

struct GameTypeState : NativePayload {
    struct Timer { double at; int id; };
    std::vector<Timer> timers;
    std::vector<int> callbacks;
    int  eventMask = 0;
    bool controlHook = false;
    bool animateHook = false;
};

// Every GameType object the host has seen, so the dispatcher can walk them.
// Raw pointers: the VM heap owns objects for the life of the run.
static std::vector<Obj*> g_gameTypes;

static GameTypeState* gtEnsure(Value self) {
    GameTypeState* g = sysEnsure<GameTypeState>(self);
    if (g && self.t == VT::Obj && self.o) {
        if (std::find(g_gameTypes.begin(), g_gameTypes.end(), self.o)
            == g_gameTypes.end())
            g_gameTypes.push_back(self.o);
    }
    return g;
}

// EVENT_* from GameRef's static finals, resolved once.
struct EventConsts {
    bool ok = false;
    int any = 0, command = 0, time = 0, cursor = 0, hotkey = 0;
    int triggerOn = 0, triggerOff = 0;
    std::string err;
};

static EventConsts& eventConsts(VM& vm) {
    static EventConsts ec;
    static bool tried = false;
    if (tried) return ec;
    tried = true;
    Class* c = vm.find("java.util.resource.GameRef");
    if (!c) { ec.err = "no class java.util.resource.GameRef"; return ec; }
    vm.runStaticInit(c);
    auto get = [&](const char* n, int& out) -> bool {
        auto it = c->statics.find(n);
        if (it == c->statics.end()) { ec.err = std::string("no static ") + n; return false; }
        out = it->second.asI();
        return true;
    };
    ec.ok = get("EVENT_ANY", ec.any) && get("EVENT_COMMAND", ec.command) &&
            get("EVENT_TIME", ec.time) && get("EVENT_CURSOR", ec.cursor) &&
            get("EVENT_HOTKEY", ec.hotkey);
            get("EVENT_TRIGGER_ON", ec.triggerOn);
            get("EVENT_TRIGGER_OFF", ec.triggerOff);
    return ec;
}

const char* gameEventConstsError(VM& vm) {
    EventConsts& ec = eventConsts(vm);
    return ec.ok ? nullptr : ec.err.c_str();
}

// The event mask a GameType object currently carries, or -1 when it has
// never set one. The cursor needs this: Group.deactivate() clears
// EVENT_CURSOR rather than destroying anything, so a hidden dialog's boxes
// are still in the list and must stop catching clicks.
// --- the key queue --------------------------------------------------------
static std::deque<int> gKeyQueue;
static int gKeyNow = 0;
static float gCursorX = 0.5f, gCursorY = 0.5f;     // 0..1, y from the top
void hostSetCursor(float x, float yTop) { gCursorX = x; gCursorY = yTop; }
// lastKey() calls in this frame: `Input.flushKeys` is `while (lastKey());`,
// which never ends against a key latched for the whole frame.
static int gKeyReads = 0;
// The last key the queue delivered and the frame it came, so a scripted run
// (no window, so nothing is ever held) can still press a hotkey.
static int gKeyFrameNo = 0, gKeyRecentScan = 0, gKeyRecentFrame = -100;
void gameKeyPush(int ascii, int scan) {
    gKeyQueue.push_back(((ascii & 0xFFFF) << 16) | (scan & 0xFF));
}
// Call once per frame, before the script hooks run.
// The last characters typed, whatever had focus: the engine's cheat check
// (GameLogic.kismajomCheck, called by the garage's tune button) matches the
// end of this against the cheat words.
static std::string gTyped;
void gameKeyFrame() {
    gKeyFrameNo++;
    gKeyReads = 0;
    if (gKeyQueue.empty()) { gKeyNow = 0; return; }
    gKeyNow = gKeyQueue.front();
    gKeyQueue.pop_front();
    if (gKeyNow & 0xFF) { gKeyRecentScan = gKeyNow & 0xFF; gKeyRecentFrame = gKeyFrameNo; }
    const int ascii = (gKeyNow >> 16) & 0xFFFF;
    if (ascii >= 32 && ascii < 127) {
        gTyped += (char)std::tolower(ascii);
        if (gTyped.size() > 64) gTyped.erase(0, gTyped.size() - 64);
    }
}
std::string& gameTypedHistory() { return gTyped; }

int gameEventMaskOf(Obj* o) {
    if (!o) return -1;
    const auto* g = o->get<GameTypeState>();
    return g ? g->eventMask : -1;
}

int gameEventMaskFor(VM& vm, const char* which) {
    EventConsts& ec = eventConsts(vm);
    if (!ec.ok) return 0;
    std::string w(which);
    if (w == "TIME")    return ec.time;
    if (w == "HOTKEY")  return ec.hotkey;
    if (w == "CURSOR")  return ec.cursor;
    if (w == "COMMAND") return ec.command;
    if (w == "ANY")     return ec.any;
    if (w == "TRIGGER_ON")  return ec.triggerOn;
    if (w == "TRIGGER_OFF") return ec.triggerOff;
    return 0;
}

// Fire everything due at `now`, then the per-frame hooks. Returns the number
// of script entry points actually invoked.
int dispatchGameEvents(VM& vm, double now, float dt) {
    EventConsts& ec = eventConsts(vm);
    int fired = 0;
    // A frame was rendered: wake whoever waits on Frontend.render, the
    // GfxEngine. LoadingScreen's thread is a loop of
    //     Frontend.render.wait();  if(!System.isLoading()) hide(); ...
    // and every state that ends in loadingScreen.display() - Garage,
    // CarLot, CarSelect, TrackSelect - blocks on termSig until that loop
    // gets round to hide(). Nothing notified the engine object, so the
    // career sat on PLEASE WAIT / LOADING... over a built garage forever.
    if (Class* fe = vm.find("java.render.Frontend")) {
        auto it = fe->statics.find("render");
        if (it != fe->statics.end() && it->second.t == VT::Obj && it->second.o)
            schedOf(vm).notifyOn(it->second.o, true);
    }
    // Index: a handler may construct more GameTypes.
    for (size_t i = 0; i < g_gameTypes.size(); i++) {
        Obj* o = g_gameTypes[i];
        if (!o || !o->cls) continue;
        auto* g = o->get<GameTypeState>();
        if (!g) continue;

        if (ec.ok && (g->eventMask & ec.time)) {
            // Collect first: the handler re-arms with addTimer and would
            // otherwise grow the vector being walked.
            std::vector<int> due;
            for (auto it = g->timers.begin(); it != g->timers.end(); ) {
                if (it->at <= now) { due.push_back(it->id); it = g->timers.erase(it); }
                else ++it;
            }
            for (int id : due) {
                Method* m = vm.resolve(o->cls, "handleEvent",
                                       "(Ljava.util.resource.GameRef;II)V");
                if (!m) break;
                std::vector<Value> args{ Value::nil(), Value::ofInt(ec.time),
                                         Value::ofInt(id) };
                size_t before = g->timers.size();
                vm.invoke(m, Value::ofObj(o), args);
                if (getenv("SLRR_LOOP_TRACE"))
                    std::printf("[trace] fire id=%d at now=%.3f  timers %zu -> %zu\n",
                                id, now, before, g->timers.size());
                fired++;
            }
        }
        // The three hooks do NOT share a signature. GameType declares
        //     public void control(float t){}
        //     public void drive(){}
        //     public void animate(){}
        // and resolving all three as (F)V meant only control() could ever be
        // found: no animate() and no drive() hook fired in this host, which
        // is every Osd's per-frame work - the keyboard poll, slider drags,
        // tooltips - silently never running.
        auto perFrame = [&](const char* nm, bool takesDt) {
            Method* m = vm.resolve(o->cls, nm, takesDt ? "(F)V" : "()V");
            if (!m) return;
            std::vector<Value> args;
            if (takesDt) args.push_back(Value::ofFlt(dt));
            vm.invoke(m, Value::ofObj(o), args);
            fired++;
        };
        // Which hooks an object asked for is the registerCallback list, and
        // the id is the selector: GII_CONTROL 8 -> control(t), GII_DRIVE 9 ->
        // drive(), GII_ANIMATE 28 -> animate(). enableAnimateHook() is not a
        // native at all - GameType.java defines it as
        //     registerCallback( GII_ANIMATE );
        // so the host's own enable*Hook natives are shadowed by script and
        // never run, and the flags they set stayed false for every object.
        // Copy first: a hook may register or unregister callbacks.
        bool wantControl = g->controlHook, wantDrive = g->controlHook;
        bool wantAnimate = g->animateHook;
        for (int id : g->callbacks) {
            if (id == 8)  wantControl = true;
            if (id == 9)  wantDrive = true;
            if (id == 28) wantAnimate = true;
        }
        if (wantControl) perFrame("control", true);
        if (wantDrive)   perFrame("drive", false);
        if (wantAnimate) perFrame("animate", false);
    }
    return fired;
}

size_t gameTypeCount() { return g_gameTypes.size(); }

void gameDumpTimers(double now) {
    for (Obj* o : g_gameTypes) {
        if (!o) continue;
        auto* g = o->get<GameTypeState>();
        if (!g || g->timers.empty()) continue;
        std::printf("   [timers] %s mask %#x:",
                    o->cls ? o->cls->name.c_str() : "?", g->eventMask);
        for (const auto& t : g->timers)
            std::printf("  id %d at %+.2f", t.id, t.at - now);
        std::printf("\n");
    }
}

size_t gameTimerTotal() {
    size_t n = 0;
    for (Obj* o : g_gameTypes) {
        if (!o) continue;
        if (auto* g = o->get<GameTypeState>())
            n += g->timers.size();
    }
    return n;
}

static void installGameType(VM& vm) {
    vm.registerNative("java.lang.GameType.addTimer(FI)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            GameTypeState* g = gtEnsure(self);
            // The argument is a DELAY; the engine fires once and the script
            // re-arms. Stored as an absolute deadline on the virtual clock.
            if (g && a.size() >= 2) {
                g->timers.push_back({ schedOf(v).now() + a[0].asF(), a[1].asI() });
                if (getenv("SLRR_LOOP_TRACE"))
                    std::printf("[trace] addTimer(delay=%g id=%d) -> at=%.3f "
                                "(now=%.3f) queue=%zu\n",
                                a[0].asF(), a[1].asI(),
                                schedOf(v).now() + a[0].asF(), schedOf(v).now(),
                                g->timers.size());
            }
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.removeAllTimers()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->timers.clear();
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.registerCallback(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            GameTypeState* g = gtEnsure(self);
            if (g && !a.empty()) g->callbacks.push_back(a[0].asI());
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.unregisterCallback(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            GameTypeState* g = gtEnsure(self);
            if (g && !a.empty()) {
                int id = a[0].asI();
                g->callbacks.erase(
                    std::remove(g->callbacks.begin(), g->callbacks.end(), id),
                    g->callbacks.end());
            }
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.unregisterCallbacks()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->callbacks.clear();
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.setEventMask(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            GameTypeState* g = gtEnsure(self);
            if (g && !a.empty()) g->eventMask |= a[0].asI();
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.clearEventMask(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            GameTypeState* g = gtEnsure(self);
            if (g && !a.empty()) g->eventMask &= ~a[0].asI();
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.enableControlHook()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->controlHook = true;
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.disableControlHook()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->controlHook = false;
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.enableAnimateHook()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->animateHook = true;
            return Value::nil();
        });
    vm.registerNative("java.lang.GameType.disableAnimateHook()V",
        [](VM&, Value self, std::vector<Value>&) {
            GameTypeState* g = gtEnsure(self);
            if (g) g->animateHook = false;
            return Value::nil();
        });
}

// --------------------------------------------------------------- SfxTable
//
// A list of (resource, 5 floats) rows. The engine mixes them; here they are
// stored so that scripts which build, count and clear the table behave, and
// an audio backend has somewhere to read from later.

struct SfxTableState : NativePayload {
    struct Item { Obj* res; float p[5]; };
    std::vector<Item> items;
    void refs(std::vector<Obj*>& out) const override { for (const Item& i : items) out.push_back(i.res); }
};

// The rows of a table, as the mixer wants them.
bool sfxTableRows(Obj* table, std::vector<EngineSample>& out) {
    SfxTableState* s = table ? table->get<SfxTableState>() : nullptr;
    if (!s) return false;
    for (const SfxTableState::Item& it : s->items) {
        const RpkEntry* e = sfxEntryOf(it.res);
        if (!e || e->sourceFile().empty()) continue;
        EngineSample r;
        r.file = e->sourceFile();
        r.pitch = it.p[0]; r.pmin = it.p[1]; r.pmax = it.p[2]; r.vmin = it.p[3]; r.vmax = it.p[4];
        out.push_back(r);
    }
    return !out.empty();
}

static void installSfxTable(VM& vm) {
    auto add = [](VM&, Value self, std::vector<Value>& a) {
        SfxTableState* s = sysEnsure<SfxTableState>(self);
        if (!s) return Value::ofInt(-1);
        SfxTableState::Item it{};
        it.res = (!a.empty() && a[0].t == VT::Obj) ? a[0].o : nullptr;
        for (int i = 0; i < 5; i++)
            it.p[i] = (a.size() > (size_t)(i + 1)) ? a[i + 1].asF() : 0.f;
        s->items.push_back(it);
        if (getenv("SLRR_SFX_TRACE")) {
            const RpkEntry* e = sfxEntryOf(it.res);
            std::printf("[sfx] table %p add %s (%s) pitch %.3f p %.3f..%.3f v %.3f..%.3f\n", (void*)self.o,
                        e ? e->name.c_str() : "?", e ? e->sourceFile().c_str() : "", it.p[0], it.p[1], it.p[2], it.p[3], it.p[4]);
        }
        return Value::ofInt(static_cast<int32_t>(s->items.size() - 1));
    };
    vm.registerNative(
        "java.game.parts.SfxTable.AddItemPtr"
        "(Ljava.util.resource.ResourceRef;FFFFF)I", add);
    vm.registerNative(
        "java.game.parts.SfxTable.addItem"
        "(Ljava.util.resource.ResourceRef;FFFFF)V",
        [add](VM& v, Value self, std::vector<Value>& a) {
            add(v, self, a);
            return Value::nil();
        });
    vm.registerNative("java.game.parts.SfxTable.getItems()I",
        [](VM&, Value self, std::vector<Value>&) {
            SfxTableState* s = sysPayload<SfxTableState>(self);
            return Value::ofInt(s ? (int32_t)s->items.size() : 0);
        });
    vm.registerNative("java.game.parts.SfxTable.clear()V",
        [](VM&, Value self, std::vector<Value>&) {
            SfxTableState* s = sysEnsure<SfxTableState>(self);
            if (s) s->items.clear();
            return Value::nil();
        });
}

// --------------------------------------------------------------- Vehicle
//
// getSpeedSquare at 0x00480500 is the SQUARE of the speed: the same
// sum-of-squares sequence setArm uses, but with no `fsqrt` at the end. Worth
// being explicit about, because a script comparing against a speed threshold
// has to compare against the threshold squared, and a host that silently
// returned the speed would make every such comparison wrong by a square.

struct VehicleState : NativePayload {
    float vel[3] = {0, 0, 0};
    int horn = 0;
    float crime = 0.f;
};

// The car the host is driving (the career's city): where it is and how fast.
static bool  gDriven = false;
static float gDrivenPos[3] = {0, 0, 0}, gDrivenSpeed = 0.f;
void hostSetDrivenCar(const float* pos, float speed) {
    gDriven = pos != nullptr;
    if (pos) { for (int k = 0; k < 3; k++) gDrivenPos[k] = pos[k]; gDrivenSpeed = speed; }
}
// The horn. A street racer is challenged by honking at it: City reads
// player.car.getHorn() on its timer and answers with "sethorn 0". A tap is
// shorter than that timer, so a press is held until it is answered (or for
// three seconds).
static double hornClock() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return duration<double>(steady_clock::now() - t0).count();
}
static double gHornUntil = -1.0;
void hostSetDrivenHorn(bool pressed) { if (pressed) gHornUntil = hornClock() + 3.0; }
void hostClearHorn() { gHornUntil = -1.0; }
static bool isDriven(Value self) {
    if (!gDriven) return false;
    NodeState* n = nodeOf(self);
    return n && std::fabs(n->pos[0] - gDrivenPos[0]) + std::fabs(n->pos[2] - gDrivenPos[2]) < 1.f;
}

static void installVehicle(VM& vm) {
    vm.registerNative("java.game.Vehicle.getSpeedSquare()F",
        [](VM&, Value self, std::vector<Value>&) {
            if (gDriven)
                if (NodeState* n = nodeOf(self))
                    if (std::fabs(n->pos[0] - gDrivenPos[0]) + std::fabs(n->pos[2] - gDrivenPos[2]) < 1.f)
                        return Value::ofFlt(gDrivenSpeed * gDrivenSpeed);
            VehicleState* v = sysEnsure<VehicleState>(self);
            if (!v) return Value::ofFlt(0.f);
            return Value::ofFlt(v->vel[0]*v->vel[0]
                              + v->vel[1]*v->vel[1]
                              + v->vel[2]*v->vel[2]);
        });
    vm.registerNative("java.game.Vehicle.getHorn()I",
        [](VM&, Value self, std::vector<Value>&) {
            if (isDriven(self)) return Value::ofInt(hornClock() < gHornUntil ? 1 : 0);
            VehicleState* v = sysPayload<VehicleState>(self);
            return Value::ofInt(v ? v->horn : 0);
        });
    // The speed the police hold the car to where it is, m/s; City allows ten
    // per cent over it (`maxSpeed = hasCrime()*1.1`) and a negative answer
    // means nothing is enforced. On a street lane that is 50 km/h; away
    // from the network (a track, a car park, the countryside) nothing. It
    // answered 0, which made every speed an offence to a passing patrol.
    vm.registerNative("java.game.Vehicle.hasCrime()F",
        [](VM&, Value self, std::vector<Value>&) {
            float at[3] = {0, 0, 0};
            if (isDriven(self)) { for (int k = 0; k < 3; k++) at[k] = gDrivenPos[k]; }
            else if (NodeState* n = nodeOf(self)) { for (int k = 0; k < 3; k++) at[k] = n->pos[k]; }
            else return Value::ofFlt(-1.f);
            if (groundNet().paths.empty()) return Value::ofFlt(-1.f);
            const Projection pr = groundNet().project(GVec{at[0], at[1], at[2]});
            if (!pr.ok || pr.dist > 8.f) return Value::ofFlt(-1.f);
            return Value::ofFlt(50.f / 3.6f);
        });
}

// --------------------------------------------------------------- GameRef
//
// getScriptInstance returns the script object a game entity is bound to.
// isScripted asks whether it is bound to a named class. Both are answered
// from a host-side binding rather than the engine's resource table, so a
// GameRef nothing has bound reports honestly as unscripted instead of
// returning an object the script would then call methods on.

struct GameRefState : NativePayload {
    Obj* instance = nullptr;
    std::string clsName;
    float pos[3] = {0, 0, 0};
    float ypr[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    Obj* parent = nullptr;
    std::vector<int> events;
    void refs(std::vector<Obj*>& out) const override { out.push_back(instance); out.push_back(parent); }
};

static void installGameRef(VM& vm) {
    vm.registerNative(
        "java.util.resource.GameRef.getScriptInstance()Ljava.lang.Object;",
        [](VM&, Value self, std::vector<Value>&) {
            GameRefState* g = sysPayload<GameRefState>(self);
            if (g && g->instance) return Value::ofObj(g->instance);
            // An entity GameRef.create() built IS its script object - a part
            // comes back as its own class - so a handle onto it (the
            // garage's `new GameRef(id)` from a cursor event) answers with
            // that object. Without this the Mechanic never saw a Part under
            // the mouse and could neither name nor remove one.
            if (self.t == VT::Obj && self.o) {
                Obj* real = nodeReal(self.o);
                NodeState* n = real ? real->get<NodeState>() : nullptr;
                if (real && real->cls && n && n->instantiated && n->assigned
                    && real->cls->name != "java.util.resource.GameRef"
                    && real->cls->name != "java.util.resource.ResourceRef")
                    return Value::ofObj(real);
            }
            return Value::nil();
        });
    vm.registerNative(
        "java.util.resource.GameRef.isScripted(Ljava.lang.String;)I",
        [](VM& v, Value self, std::vector<Value>& a) {
            GameRefState* g = sysPayload<GameRefState>(self);
            const std::string* want = (!a.empty() && a[0].t == VT::Str) ? a[0].s : nullptr;
            // A live entity: its own script object.
            Obj* live = nullptr;
            if (g && g->instance) live = g->instance;
            else if (self.t == VT::Obj && self.o) {
                Obj* real = nodeReal(self.o);
                NodeState* n = real ? real->get<NodeState>() : nullptr;
                if (real && real->cls && n && n->instantiated
                    && real->cls->name != "java.util.resource.GameRef"
                    && real->cls->name != "java.util.resource.ResourceRef") live = real;
            }
            Class* c = live ? live->cls : scriptClassOfEntry(v, self);
            if (getenv("SLRR_SCRIPTED_TRACE")) {
                NodeState* tn = nodeOf(self);
                std::printf("[scripted] %s %s rid %x:%x want %s -> class %s\n", tn ? tn->name.c_str() : "?",
                            self.o && self.o->cls ? self.o->cls->name.c_str() : "?", tn ? tn->ridPack : 0, tn ? tn->ridId : 0,
                            want ? want->c_str() : "(any)", c ? c->name.c_str() : "-");
            }
            if (c) {
                // isScripted() / isScripted(null): has a script at all.
                if (!want) return Value::ofInt(1);
                if (c->name == *want || v.isSubclassOf(c, *want)) return Value::ofInt(1);
            }
            if (!g || !want) return Value::ofInt(0);
            if (g->clsName == *want) return Value::ofInt(1);
            if (!a[0].s) return Value::ofInt(0);
            // A subclass of the named class also counts as scripted by it,
            // which is how the shipped scripts use this - they test for a base
            // class such as Vehicle and expect any car to answer yes.
            if (g->instance && g->instance->cls
                && v.isSubclassOf(g->instance->cls, *a[0].s))
                return Value::ofInt(1);
            return Value::ofInt(0);
        });
    vm.registerNative("java.util.resource.GameRef.getPos()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            // The pose setMatrix wrote, on the node. GameRefState kept a
            // second copy nothing ever wrote, so the garage saved its camera
            // as (0, 0, 0) and came back looking straight down at the floor.
            NodeState* g = nodeOf(self);
            Class* vc = v.find("java.lang.Vector3");
            if (!vc) return Value::nil();
            Obj* o = v.alloc(vc);
            const char* n[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = vc->fieldSlot.find(n[i]);
                if (it != vc->fieldSlot.end())
                    o->fields[it->second] = Value::ofFlt(g ? g->pos[i] : 0.f);
            }
            return Value::ofObj(o);
        });
    vm.registerNative("java.util.resource.GameRef.getOri()Ljava.lang.Ypr;",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* g = nodeOf(self);
            Class* yc = v.find("java.lang.Ypr");
            if (!yc) return Value::nil();
            Obj* o = v.alloc(yc);
            const char* n[3] = {"yaw", "pitch", "roll"};
            for (int i = 0; i < 3; i++) {
                auto it = yc->fieldSlot.find(n[i]);
                if (it != yc->fieldSlot.end())
                    o->fields[it->second] = Value::ofFlt(g ? g->ypr[i] : 0.f);
            }
            return Value::ofObj(o);
        });
    vm.registerNative("java.util.resource.GameRef.getVel()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            GameRefState* g = sysEnsure<GameRefState>(self);
            Class* vc = v.find("java.lang.Vector3");
            if (!vc) return Value::nil();
            Obj* o = v.alloc(vc);
            const char* n[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = vc->fieldSlot.find(n[i]);
                if (it != vc->fieldSlot.end())
                    o->fields[it->second] = Value::ofFlt(g ? g->vel[i] : 0.f);
            }
            return Value::ofObj(o);
        });
    vm.registerNative("java.util.resource.GameRef.setParent"
                      "(Ljava.util.resource.GameRef;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            GameRefState* g = sysEnsure<GameRefState>(self);
            if (g && !a.empty() && a[0].t == VT::Obj) g->parent = a[0].o;
            return Value::nil();
        });
    vm.registerNative("java.util.resource.GameRef.queueEvent"
                      "(Ljava.util.resource.ResourceRef;ILjava.lang.String;)V",
        [](VM& vm2, Value self, std::vector<Value>& a) {
            GameRefState* g = sysEnsure<GameRefState>(self);
            // (resource, eventId, name) - the id is the SECOND argument.
            if (self.t == VT::Obj && self.o && a.size() > 2 && a[2].t == VT::Str && a[2].s)
                nodeRecordCommand(self.o, *a[2].s);
            if (self.t == VT::Obj && self.o && a.size() > 2 && a[2].t == VT::Str && a[2].s
                && a[2].s->compare(0, 8, "install ") == 0)
                hostInstallCommand(vm2, self.o, *a[2].s);
            if (g && a.size() > 1) g->events.push_back(a[1].asI());
            return Value::nil();
        });
}

// ----------------------------------------------------------------- input
//
// There is no device here, so axis values read as neutral and no key is
// pressed. Two things are real rather than stubbed:
//
//   getDeviceName(i) answers from the game's own
//   save/controls/active_control_set, which stores the device list in the
//   File.write(String) encoding - u32 length including the NUL, then that many
//   bytes. So a script enumerating devices sees what the game last saw:
//   SysKeyboard, SysMouse, Wireless Controller, and so on.
//
//   axisName(device, axis) answers from the axis-name table below, which is
//   the AXIS_* constant block in java.io.Input.
//
// The hotkey registry records what a script registers and which key it wants,
// so register/delete/flush behave and checkHotkeys has something to iterate.
// Nothing fires them, because that needs the event loop.

struct Hotkey {
    int axis = 0, mode = 0, code = 0;   // code: the event filter (F_KEY_PRESS 1, F_KEY_RELEASE 2)
    Obj* target = nullptr;              // the script's Hotkey
    Obj* handler = nullptr;             // who hears it: the Osd, or GameLogic for a global key
    Obj* owner = nullptr;               // the Osd it belongs to; null = global
    bool wasDown = false;
};

static std::vector<Hotkey> gHotkeys;
static std::string gInputRoot = ".";
void setInputRoot(const std::string& r) { gInputRoot = r; }
const std::string& inputRoot() { return gInputRoot; }

// Parsed once from the game's control-set file.
static std::vector<std::string>& deviceNames() {
    static std::vector<std::string> names;
    static bool loaded = false;
    if (loaded) return names;
    loaded = true;
    const std::string path = gInputRoot + "/save/controls/active_control_set";
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return names;
    char magic[4] = {0};
    if (std::fread(magic, 1, 4, fp) == 4 && !std::memcmp(magic, "SDAT", 4)) {
        // SDAT(4) version(4) CTRL(4) chunksize(4), then the count.
        std::fseek(fp, 16, SEEK_SET);
        uint32_t n = 0;
        if (std::fread(&n, 4, 1, fp) == 1 && n <= 64) {
            for (uint32_t i = 0; i < n; i++) {
                uint32_t len = 0;
                if (std::fread(&len, 4, 1, fp) != 1) break;
                if (len == 0 || len > 4096) break;
                std::string buf(len, '\0');
                if (std::fread(&buf[0], 1, len, fp) != len) break;
                size_t z = buf.find('\0');
                if (z != std::string::npos) buf.resize(z);
                names.push_back(buf);
            }
        }
    }
    std::fclose(fp);
    return names;
}

// Whether a hotkey's key is down. Input.VIRTUAL (1) names an engine axis,
// down when any key or button the control set bound to it is; Input.KEY (2)
// a scan code. The menu axes have the engine's own keys when the control
// set binds nothing to them.
static bool scanDown(int dik) {
    if (dik <= 0) return false;
    if (hostInputLive() && hostInputAxis(0, dik) > 0.5f) return true;
    return gKeyRecentScan == dik && gKeyFrameNo - gKeyRecentFrame < 6;
}
static bool hotkeyDown(const Hotkey& h) {
    if (h.mode & 1) {
        int key[16], dev[16];
        float f3[16];
        const size_t n = controllerAxisKeys(h.axis, key, dev, nullptr, nullptr, nullptr, f3, 16);
        bool bound = false;
        for (size_t i = 0; i < n; i++) {
            if (dev[i] == 0) { bound = true; if (scanDown(key[i])) return true; }
            else if (dev[i] >= 2) {
                bound = true;
                const float x = hostInputAxis(dev[i], key[i]);
                if ((f3[i] >= 0.f ? x : -x) > 0.5f) return true;
            }
        }
        if (bound) return false;
        switch (h.axis) {
            case 34: return scanDown(28) || scanDown(156);      // SELECT: Enter, keypad Enter
            case 35: return scanDown(1);                        // CANCEL: Esc
            case 36: return scanDown(1);                        // MENU: Esc
            case 55: return scanDown(200);                      // MENU_UP
            case 56: return scanDown(208);                      // MENU_DOWN
            case 57: return scanDown(203);                      // MENU_LEFT
            case 58: return scanDown(205);                      // MENU_RIGHT
            case 63: return scanDown(183);                      // PRINTSCREEN: SysRq
            default: return false;
        }
    }
    return scanDown(h.axis);
}

static void installInput(VM& vm) {
    vm.registerNative("java.io.Input.getDeviceName(I)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            const int i = a.empty() ? 0 : a[0].asI();
            // With a window there are real devices to list; a headless run
            // answers with what the game last saw, from its control set.
            if (hostInputLive()) {
                const std::string nm = hostInputDeviceName(i);
                if (i < 0 || nm.empty()) return Value::nil();
                return Value::ofStr(v.intern(nm));
            }
            const auto& d = deviceNames();
            // NULL past the end, not "". Every caller walks the list with
            //     while (i < n && (name = Input.getDeviceName(i)) != null)
            // and an empty string is not null, so an out-of-range "" turned
            // Input.initControllers and ControlSet.<init> into infinite
            // loops - 3.1 million calls before the node budget stopped the
            // city from entering at all.
            if (i < 0 || (size_t)i >= d.size()) return Value::nil();
            return Value::ofStr(v.intern(d[i]));
        });

    vm.registerNative("java.io.Input.axisName(II)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            // Enough of the AXIS_* block to be useful; an unknown index gets
            // its number rather than an invented name, so a script building a
            // bindings UI shows something traceable instead of a wrong label.
            static const char* kAxis[] = {
                "steer", "throttle", "brake", "handbrake", "clutch",
                "shift_up", "shift_down", "look_left", "look_right",
                "horn", "nitro", "starter", "lights", "camera"
            };
            const int i = a.size() > 1 ? a[1].asI() : 0;
            // (device, axis): the name of a key, a button or a stick axis -
            // what the bindings screen shows next to each control.
            if (hostInputLive())
                return Value::ofStr(v.intern(hostInputAxisName(a.empty() ? 0 : a[0].asI(), i)));
            if (i >= 0 && (size_t)i < sizeof kAxis / sizeof *kAxis)
                return Value::ofStr(v.intern(kAxis[i]));
            char buf[32];
            std::snprintf(buf, sizeof buf, "axis%d", i);
            return Value::ofStr(v.intern(buf));
        });

    vm.registerNative("java.io.Input.getAxis(II)F",
        [](VM&, Value, std::vector<Value>& a) {
            // Neutral when headless: anything else would make a script-only
            // run drive the car.
            if (!hostInputLive() || a.size() < 2) return Value::ofFlt(0.f);
            return Value::ofFlt(hostInputAxis(a[0].asI(), a[1].asI()));
        });
    vm.registerNative("java.io.Input.activeAxis(I)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (!hostInputLive() || a.empty()) return Value::ofInt(-1);
            return Value::ofInt(hostInputActive(a[0].asI()));
        });
    // The keyboard, as the toolkit reads it: Osd.control() polls lastKey()
    // once a frame, takes `ascii = lastKey >> 16` and hands it to the active
    // StringInput, and matches `lastKey & 0xFF` against hotkey scan codes.
    // The host latches one queued key per frame (gameKeyFrame), so every Osd
    // polling in that frame sees the same key and none sees it twice.
    vm.registerNative("java.io.Input.lastKey()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(++gKeyReads > 64 ? 0 : gKeyNow); });

    vm.registerNative("java.io.Input.createHotkey"
                      "(IILjava.io.Hotkey;Ljava.util.resource.GameRef;"
                      "Ljava.render.Osd;I)V",
        [](VM&, Value, std::vector<Value>& a) {
            Hotkey h;
            if (a.size() > 0) h.axis = a[0].asI();
            if (a.size() > 1) h.mode = a[1].asI();
            if (a.size() > 2 && a[2].t == VT::Obj) h.target = a[2].o;
            if (a.size() > 3 && a[3].t == VT::Obj) h.handler = a[3].o;
            if (a.size() > 4 && a[4].t == VT::Obj) h.owner = a[4].o;
            h.code = a.size() > 5 ? a[5].asI() : 1;
            if (!h.code) h.code = 1;
            // A key already down when its hotkey appears (the Enter that
            // opened this dialog) is not a press for it.
            h.wasDown = hotkeyDown(h);
            for (Hotkey& e : gHotkeys)
                if (e.target == h.target && h.target) { e = h; return Value::nil(); }
            gHotkeys.push_back(h);
            return Value::nil();
        });
    vm.registerNative("java.io.Input.deleteHotkey(Ljava.io.Hotkey;)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || a[0].t != VT::Obj) return Value::nil();
            Obj* t = a[0].o;
            gHotkeys.erase(
                std::remove_if(gHotkeys.begin(), gHotkeys.end(),
                               [t](const Hotkey& h) { return h.target == t; }),
                gHotkeys.end());
            return Value::nil();
        });
    // "porgesmentesites" - debouncing, not deleting: whatever is down now
    // counts as already handled, so a key held across a screen change does
    // not fire again on the next one.
    vm.registerNative("java.io.Input.flushHotkeys()V",
        [](VM&, Value, std::vector<Value>&) {
            for (Hotkey& h : gHotkeys) h.wasDown = hotkeyDown(h);
            gKeyRecentFrame = -100;
            return Value::nil();
        });
    // Frontend's HotkeyWatcher calls this twenty times a second with the
    // focused Osd: the native half of the toolkit's key handling (Osd.control
    // has the script version commented out - "nativ szinten implementalva").
    // Each of that Osd's hotkeys, and every global one, is tested; on a
    // press (or a release, if its filter asks) the Hotkey's `state` is set
    // and its handler hears handleEvent(Hotkey) - Osd.handleEvent runs the
    // command, GameLogic.handleEvent the music and screenshot keys.
    vm.registerNative("java.io.Input.checkHotkeys"
                      "(Ljava.util.resource.GameRef;Ljava.render.Osd;)V",
        [](VM& v, Value, std::vector<Value>& a) {
            Obj* focus = (a.size() > 1 && a[1].t == VT::Obj) ? a[1].o : nullptr;
            struct Fire { Obj* handler; Obj* target; int state; };
            std::vector<Fire> fire;
            for (Hotkey& h : gHotkeys) {
                if (h.owner && h.owner != focus) continue;
                const bool down = hotkeyDown(h);
                if (down == h.wasDown) continue;
                h.wasDown = down;
                if ((down && (h.code & 1)) || (!down && (h.code & 2)))
                    if (h.handler && h.target) fire.push_back({h.handler, h.target, down ? 1 : 0});
            }
            for (const Fire& f : fire) {
                if (f.target->cls) {
                    auto it = f.target->cls->fieldSlot.find("state");
                    if (it != f.target->cls->fieldSlot.end() && (size_t)it->second < f.target->fields.size())
                        f.target->fields[it->second] = Value::ofInt(f.state);
                }
                if (!f.handler->cls) continue;
                Method* m = v.resolve(f.handler->cls, "handleEvent", "(Ljava.io.Hotkey;)V");
                if (!m) continue;
                if (getenv("SLRR_HOTKEY_TRACE"))
                    std::printf("[hotkey] %s.handleEvent state %d\n", f.handler->cls->name.c_str(), f.state);
                std::vector<Value> args{Value::ofObj(f.target)};
                v.invoke(m, Value::ofObj(f.handler), args);
            }
            return Value::nil();
        });

    // Where the mouse is, in the toolkit's screen space: -1..1 across, -1 at
    // the top (Osd.mapClickPosH maps it into a viewport the same way the
    // Osd places its gadgets). Sliders drag by it; RaceSetup scrolls the map
    // when it nears an edge.
    vm.registerNative("java.io.MouseCursor.getPos()Ljava.lang.Vector3;",
        [](VM& v, Value, std::vector<Value>&) {
            Class* vc = v.find("java.lang.Vector3");
            if (!vc) return Value::nil();
            Obj* o = v.alloc(vc);
            const float xy[2] = {gCursorX * 2.f - 1.f, gCursorY * 2.f - 1.f};
            static const char* nm[2] = {"x", "y"};
            for (int i = 0; i < 2; i++) {
                auto it = vc->fieldSlot.find(nm[i]);
                if (it != vc->fieldSlot.end() && (size_t)it->second < o->fields.size())
                    o->fields[it->second] = Value::ofFlt(xy[i]);
            }
            return Value::ofObj(o);
        });
    vm.registerNative("java.io.MouseCursor.getPickedPos()Ljava.lang.Vector3;",
        [](VM&, Value, std::vector<Value>&) {
            // No scene to pick against. Null is the honest answer and is what
            // a script tests for; a zero vector would read as a valid hit at
            // the world origin.
            return Value::nil();
        });
}

void installSysNatives(VM& vm) {
    // What this module holds for the collector.
    vm.gcAddRoots([&vm](std::vector<Obj*>& objs, std::vector<const Value*>& vals) {
        schedOf(vm).gcRoots(objs, vals);
        for (const Hotkey& h : gHotkeys) { objs.push_back(h.target); objs.push_back(h.handler); objs.push_back(h.owner); }
        objs.insert(objs.end(), g_gameTypes.begin(), g_gameTypes.end());
        for (const Notification& n : gameNotifications()) { objs.push_back(n.owner); objs.push_back(n.target); }
    });
    installThread(vm);
    installFindFile(vm);
    installFileRest(vm);
    installSystemRest(vm);
    installObjectRest(vm);
    installGameType(vm);
    installSfxTable(vm);
    installVehicle(vm);
    installGameRef(vm);
    installResID(vm);
    installInput(vm);
}

}  // namespace slrr
