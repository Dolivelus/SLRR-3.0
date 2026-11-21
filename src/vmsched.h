// Named vmsched, not sched: a header called sched.h in a directory that ends
// up on an -I path shadows the C library's <sched.h>, and libstdc++ reaches
// for that one through <pthread.h> on its way to std::mutex. The result is a
// build that fails deep inside <mutex> with no mention of this file. The
// Android NDK and every cross toolchain hit it; the name is the fix.
// Cooperative scheduler for script threads.
//
// The interpreter (VM::exec) is a recursive tree walker that lives on the C++
// stack, so a script thread's state IS a C++ call stack. Making frames
// suspendable by rewriting exec() into an explicit state machine would be a
// large and risky change to the one piece of the host that is already
// validated against the engine. Instead each script thread gets a real OS
// thread and therefore its own stack, and a baton guarantees that exactly one
// of them runs at any instant.
//
// So this is not concurrency. It is coroutines built out of threads, which is
// the cheapest way to get suspendable frames without touching the interpreter.
// The VM needs no locking because no two tasks ever run at once; the mutex
// here protects the scheduler's own bookkeeping and the handoff, nothing else.
//
// Shutdown and Thread.stop() unwind a task by throwing TaskKilled from inside
// the blocking helpers. A C++ thread cannot be killed from outside, and a
// script that blocks forever (`while(1){ wait(); }` - which is exactly what
// GameLogic's time refresher does) would otherwise never return.
#pragma once
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "vm.h"

namespace slrr {

class VM;
struct Obj;

// Thrown into a task to unwind its interpreter frames. Caught in the task
// body; never escapes to the host.
struct TaskKilled {};

struct Task {
    enum class St { New, Ready, Running, Sleeping, Waiting, Suspended, Done };
    int         id = 0;
    std::string name;
    std::string entry = "run";
    Obj*        self   = nullptr;   // the script Thread object
    Obj*        target = nullptr;   // Runnable passed to the constructor
    St          st = St::New;
    double      wakeAt = 0.0;       // virtual seconds, for Sleeping
    Obj*        waitOn = nullptr;   // monitor object, for Waiting
    bool        notified = false;
    bool        stopReq = false;
    bool        daemon = false;
    int         priority = 0;
    // A spawnCall task runs ONE method with these arguments instead of the
    // target's `run()`. That is how a script that might block - anything
    // that reaches Dialog.display() - gets a stack of its own to park on.
    bool              isCall = false;
    std::vector<Value> args;
    // A task whose body is HOST code that calls into the VM. The cursor uses
    // it: one tap is three events in order on one stack, and any of them may
    // end up inside Dialog.display().
    std::function<void()> hostFn;
    std::thread th;
    std::condition_variable cv;
    // Set by body() as its very last act, so shutdown() can tell a thread
    // that has really left the task from one that is merely slow or wedged.
    // join() on a wedged thread would hang the whole host at exit.
    std::atomic<bool> left{false};
};

class Sched {
public:
    explicit Sched(VM& vm) : vm_(vm) {}
    ~Sched();

    // Create a task. It does not run until the scheduler gives it the baton,
    // which matches the engine: start() returns before run() has finished.
    int spawn(Obj* threadObj, Obj* target, const std::string& entry,
              const std::string& name);

    // Run one method call on a task of its own. The host uses this for
    // anything the scripts may block inside: a UI event handler reaches
    // Dialog.display(), which is `show(); wait(); hide(); return result;`,
    // and a wait() on the scheduler's own thread cannot park - there is
    // nowhere for the host to return to. Called from the scheduler thread;
    // the call does NOT run before the next tick().
    int spawnCall(Obj* self, const std::string& method,
                  const std::vector<Value>& args, const std::string& name);

    // Run host code on a task of its own, so whatever it calls into the VM
    // can block. Does not run before the next tick().
    int spawnHost(std::function<void()> fn, const std::string& name);

    // ---- called from inside a task (no-ops on the scheduler thread) ----
    void taskSleep(double secs);     // Thread.sleep
    void taskWait(Obj* monitor);     // Object.wait
    void taskYield();                // give up the rest of the slice
    bool onTask() const;
    int  currentId() const;
    Obj* currentSelf() const;

    // ---- called from anywhere ----
    void notifyOn(Obj* monitor, bool all);   // Object.notify / notifyAll
    void requestStop(int id);
    void setSuspended(int id, bool on);
    bool alive(int id) const;
    // How many tasks have not finished - parked ones included, which is what
    // makes it the game's "is anything still waiting on the player" count.
    size_t aliveCount() const;
    Task* byThreadObj(Obj* o) const;
    // One line per task: id, name, state, what it waits on.
    void dump() const;

    // ---- scheduler side ----
    // Advance the virtual clock, wake due sleepers, then run every runnable
    // task until it blocks or finishes. Returns how many tasks it ran.
    int  tick(double dt);
    double now() const { return clock_; }
    size_t liveCount() const;
    void shutdown();                 // unwind every task and join

    long long switches = 0;
    // Every entry into Object.wait. For the shipped time refresher, whose run()
    // is `while(1){ wait(); ... }`, this counts loop iterations - which is the
    // only external evidence that the thread is really parking and resuming.
    long long waits = 0;

    // What the tasks hold for the collector: their Thread objects, targets,
    // monitors and pending arguments.
    void gcRoots(std::vector<Obj*>& objs, std::vector<const Value*>& vals) const {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto& t : tasks_) {
            objs.push_back(t->self); objs.push_back(t->target); objs.push_back(t->waitOn);
            for (const Value& v : t->args) vals.push_back(&v);
        }
    }

private:
    VM& vm_;
    mutable std::mutex m_;
    std::vector<std::unique_ptr<Task>> tasks_;
    std::condition_variable mainCv_;
    Task*  turn_ = nullptr;          // nullptr means it is the scheduler's turn
    bool   exiting_ = false;
    double clock_ = 0.0;
    int    nextId_ = 1;

    void body(Task* t);
    void giveTo(std::unique_lock<std::mutex>& lk, Task* t);
    void parkAndReturn(std::unique_lock<std::mutex>& lk);  // task -> scheduler
};

// One scheduler per host run. Held here rather than on VM so vm.h does not
// need to grow a <thread> dependency.
Sched& schedOf(VM& vm);

} // namespace slrr
