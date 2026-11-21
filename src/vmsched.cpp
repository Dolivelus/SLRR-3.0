#include <cstdio>
#include "vmsched.h"
#include <thread>
#include <chrono>
#include "vm.h"
#include <algorithm>

namespace slrr {

// The task this OS thread is running, or null on the scheduler thread. The
// blocking natives need to know who is calling them and there is no argument
// carrying it.
static thread_local Task* g_cur = nullptr;

Sched& schedOf(VM& vm) {
    static std::unique_ptr<Sched> s;
    if (!s) s.reset(new Sched(vm));
    return *s;
}

Sched::~Sched() { shutdown(); }

bool Sched::onTask() const { return g_cur != nullptr; }
int  Sched::currentId() const { return g_cur ? g_cur->id : 0; }
Obj* Sched::currentSelf() const { return g_cur ? g_cur->self : nullptr; }

Task* Sched::byThreadObj(Obj* o) const {
    for (const auto& t : tasks_) if (t->self == o) return t.get();
    return nullptr;
}

int Sched::spawn(Obj* threadObj, Obj* target, const std::string& entry,
                 const std::string& name) {
    std::unique_lock<std::mutex> lk(m_);
    auto up = std::make_unique<Task>();
    Task* t = up.get();
    t->id     = nextId_++;
    t->self   = threadObj;
    t->target = target;
    t->entry  = entry.empty() ? "run" : entry;
    t->name   = name;
    t->st     = Task::St::Ready;
    tasks_.push_back(std::move(up));
    t->th = std::thread([this, t] { body(t); });
    return t->id;
}

int Sched::spawnCall(Obj* self, const std::string& method,
                     const std::vector<Value>& args, const std::string& name) {
    if (!self || !self->cls) return 0;
    std::unique_lock<std::mutex> lk(m_);
    auto up = std::make_unique<Task>();
    Task* t = up.get();
    t->id     = nextId_++;
    t->self   = self;
    t->target = self;
    t->entry  = method;
    t->name   = name;
    t->isCall = true;
    t->args   = args;
    t->st     = Task::St::Ready;
    tasks_.push_back(std::move(up));
    t->th = std::thread([this, t] { body(t); });
    return t->id;
}

int Sched::spawnHost(std::function<void()> fn, const std::string& name) {
    if (!fn) return 0;
    std::unique_lock<std::mutex> lk(m_);
    auto up = std::make_unique<Task>();
    Task* t = up.get();
    t->id     = nextId_++;
    t->name   = name;
    t->hostFn = std::move(fn);
    t->st     = Task::St::Ready;
    tasks_.push_back(std::move(up));
    t->th = std::thread([this, t] { body(t); });
    return t->id;
}

// Hand the baton to t and wait until it comes back. Called with the lock held.
void Sched::giveTo(std::unique_lock<std::mutex>& lk, Task* t) {
    turn_ = t;
    t->st = Task::St::Running;
    switches++;
    t->cv.notify_one();
    mainCv_.wait(lk, [this] { return turn_ == nullptr; });
}

// Give the baton back to the scheduler and block until handed it again.
// Throws TaskKilled if the task has been stopped or the host is shutting down,
// which unwinds its interpreter frames.
void Sched::parkAndReturn(std::unique_lock<std::mutex>& lk) {
    Task* me = g_cur;
    turn_ = nullptr;
    mainCv_.notify_one();
    gcThreadPark();                  // the collector scans this stack while it is away
    me->cv.wait(lk, [this, me] { return turn_ == me || exiting_; });
    gcThreadUnpark();
    if (exiting_ || me->stopReq) {
        // Hand the baton back before unwinding: body() marks Done and
        // notifies, but the scheduler must not be left waiting in the gap.
        me->st = Task::St::Done;
        throw TaskKilled{};
    }
    me->st = Task::St::Running;
}

void Sched::body(Task* t) {
    int stackTop = 0;
    gcThreadBegin(&stackTop);
    struct GcEnd { ~GcEnd() { gcThreadEnd(); } } gcEnd;
    g_cur = t;
    {
        std::unique_lock<std::mutex> lk(m_);
        t->cv.wait(lk, [this, t] { return turn_ == t || exiting_; });
        if (exiting_ || t->stopReq) {
            t->st = Task::St::Done;
            turn_ = nullptr;
            mainCv_.notify_one();
            return;
        }
        t->st = Task::St::Running;
    }
    // Script runs with the lock released. Safe because the baton guarantees
    // this is the only thread executing VM code.
    try {
        // A Thread built with a Runnable target runs the target's method;
        // otherwise the receiver's own. GameLogic's refresher is the first
        // form, and its run() is static, so resolveByName must be asked on
        // the target's class with the target as receiver.
        if (t->hostFn) {
            t->hostFn();
        } else {
        Obj* recv = t->target ? t->target : t->self;
        if (recv && recv->cls) {
            if (t->isCall) {
                std::vector<Value> a = t->args;
                Method* m = vm_.resolveByArgs(recv->cls, t->entry, a);
                if (!m) m = vm_.resolveByName(recv->cls, t->entry,
                                              (int)a.size());
                if (m) vm_.invoke(m, Value::ofObj(recv), a);
            } else {
                Method* m = vm_.resolveByName(recv->cls, t->entry, 0);
                if (m) {
                    std::vector<Value> noargs;
                    vm_.invoke(m, Value::ofObj(recv), noargs);
                }
            }
        }
        }
    } catch (const TaskKilled&) {
        // stopped or shutting down; nothing to clean up
    } catch (...) {
        // A task must never take the host down, and it still owes the baton.
    }
    {
        std::unique_lock<std::mutex> lk(m_);
        t->st = Task::St::Done;
        turn_ = nullptr;
        mainCv_.notify_one();
    }
    t->left.store(true, std::memory_order_release);
}

void Sched::taskSleep(double secs) {
    if (!g_cur) return;                       // called on the scheduler thread
    std::unique_lock<std::mutex> lk(m_);
    g_cur->st = Task::St::Sleeping;
    g_cur->wakeAt = clock_ + (secs > 0 ? secs : 0);
    parkAndReturn(lk);
}

void Sched::taskWait(Obj* monitor) {
    if (!g_cur) return;
    std::unique_lock<std::mutex> lk(m_);
    waits++;
    g_cur->st = Task::St::Waiting;
    g_cur->waitOn = monitor;
    g_cur->notified = false;
    parkAndReturn(lk);
}

void Sched::taskYield() {
    if (!g_cur) return;
    std::unique_lock<std::mutex> lk(m_);
    g_cur->st = Task::St::Ready;
    parkAndReturn(lk);
}

void Sched::notifyOn(Obj* monitor, bool all) {
    std::unique_lock<std::mutex> lk(m_);
    for (auto& t : tasks_) {
        if (t->st == Task::St::Waiting && t->waitOn == monitor) {
            t->notified = true;
            t->waitOn = nullptr;
            t->st = Task::St::Ready;
            if (!all) break;
        }
    }
}

void Sched::requestStop(int id) {
    std::unique_lock<std::mutex> lk(m_);
    for (auto& t : tasks_) {
        if (t->id != id) continue;
        if (t->st == Task::St::Done) return;
        t->stopReq = true;
        // A blocked task must be made runnable so it can wake and unwind.
        if (t->st == Task::St::Waiting || t->st == Task::St::Sleeping ||
            t->st == Task::St::Suspended) {
            t->st = Task::St::Ready;
            t->waitOn = nullptr;
        }
        return;
    }
}

void Sched::setSuspended(int id, bool on) {
    std::unique_lock<std::mutex> lk(m_);
    for (auto& t : tasks_) {
        if (t->id != id || t->st == Task::St::Done) continue;
        if (on) {
            if (t->st == Task::St::Ready) t->st = Task::St::Suspended;
        } else if (t->st == Task::St::Suspended) {
            t->st = Task::St::Ready;
        }
        return;
    }
}

bool Sched::alive(int id) const {
    std::unique_lock<std::mutex> lk(m_);
    for (const auto& t : tasks_)
        if (t->id == id) return t->st != Task::St::Done;
    return false;
}

size_t Sched::aliveCount() const {
    std::unique_lock<std::mutex> lk(m_);
    size_t n = 0;
    for (const auto& t : tasks_)
        if (t && t->st != Task::St::Done) n++;
    return n;
}


size_t Sched::liveCount() const {
    std::unique_lock<std::mutex> lk(m_);
    size_t n = 0;
    for (const auto& t : tasks_) if (t->st != Task::St::Done) n++;
    return n;
}

int Sched::tick(double dt) {
    std::unique_lock<std::mutex> lk(m_);
    clock_ += dt;
    for (auto& t : tasks_) {
        if (t->st == Task::St::Sleeping && t->wakeAt <= clock_)
            t->st = Task::St::Ready;
    }
    int ran = 0;
    // Index rather than iterate: a task may spawn more while running, which
    // would invalidate an iterator into tasks_.
    for (size_t i = 0; i < tasks_.size(); i++) {
        Task* t = tasks_[i].get();
        if (t->st != Task::St::Ready) continue;
        giveTo(lk, t);
        ran++;
    }
    return ran;
}

// Every wait here is BOUNDED, and a task that will not come back is
// abandoned rather than joined. This used to be an unbounded
// `mainCv_.wait` plus an unconditional `join`, and the quick-race path -
// the first one to leave two script threads alive (Track.enter starts one
// per full entry, and a race that ends and re-enters the city starts a
// second) - deadlocked in it every time: the harness printed its whole
// result and then hung at exit, inside ~Sched, with one task wedged in
// mainCv_.notify_one(). Shutdown is terminal, so abandoning a thread
// costs nothing, and the host must never fail to exit.
void Sched::shutdown() {
    using namespace std::chrono;
    std::vector<std::thread> joins;
    {
        std::unique_lock<std::mutex> lk(m_);
        if (exiting_) return;
        exiting_ = true;
        // Wake every parked task so it can unwind and leave its thread. Each
        // needs the baton to get out of parkAndReturn, so one at a time.
        for (auto& t : tasks_) {
            if (t->st == Task::St::Done) continue;
            t->st = Task::St::Ready;
            t->stopReq = true;
            turn_ = t.get();
            t->cv.notify_one();
            if (!mainCv_.wait_for(lk, seconds(2),
                                  [this] { return turn_ == nullptr; })) {
                turn_ = nullptr;           // take the baton back by force
                t->st = Task::St::Done;
            }
        }
        for (auto& t : tasks_) {
            if (!t->th.joinable()) continue;
            // Give the thread a moment to actually leave body(); join only
            // what has, detach the rest.
            const auto until = steady_clock::now() + seconds(1);
            bool gone = t->left.load(std::memory_order_acquire);
            while (!gone && steady_clock::now() < until) {
                lk.unlock();
                std::this_thread::sleep_for(milliseconds(2));
                lk.lock();
                gone = t->left.load(std::memory_order_acquire);
            }
            if (gone) joins.push_back(std::move(t->th));
            else      t->th.detach();
        }
    }
    for (auto& j : joins) j.join();
}

void Sched::dump() const {
    std::lock_guard<std::mutex> lk(m_);
    static const char* nm[] = {"new","ready","running","sleeping","waiting","suspended","done"};
    for (const auto& t : tasks_) {
        if (t->st == Task::St::Done) continue;
        std::printf("   [task %d] %-28s %-9s", t->id, t->name.c_str(), nm[(int)t->st]);
        if (t->st == Task::St::Waiting && t->waitOn)
            std::printf(" on %s@%p", t->waitOn->cls ? t->waitOn->cls->name.c_str() : "?",
                        (void*)t->waitOn);
        if (t->st == Task::St::Sleeping) std::printf(" until %.2f", t->wakeAt);
        std::printf("\n");
    }
}

} // namespace slrr
