#include "workers.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#else
#include <semaphore.h>
#endif
namespace slrr {
namespace {
// (the system's own semaphore: MinGW's condition variable hung with several threads waiting on it)
struct Sem {
#if defined(_WIN32)
    HANDLE h = CreateSemaphoreA(nullptr, 0, 0x7fffffff, nullptr);
    void post(int n) { ReleaseSemaphore(h, n, nullptr); }
    void wait() { WaitForSingleObject(h, INFINITE); }
#else
    sem_t s;
    Sem() { sem_init(&s, 0, 0); }
    void post(int n) { while (n--) sem_post(&s); }
    void wait() { while (sem_wait(&s)) {} }
#endif
};
struct Pool {
    static constexpr int kOpen = 1 << 16;
    Sem sem;
    std::atomic<int> state{0};             // kOpen while there is work to join, and how many are at it
    std::atomic<int> next{0};
    int n = 0;
    const std::function<void(int)>* fn = nullptr;
    int threads = 0;
    Pool() {
        const char* e = std::getenv("SLRR_WORKERS");
        threads = e ? std::atoi(e) : std::min((int)std::thread::hardware_concurrency() - 2, 6);
        threads = std::max(0, std::min(threads, 32));
        // (detached and never ended: the process leaves by _Exit, and a static's end would wait for them)
        for (int i = 0; i < threads; ++i) std::thread([this] { run(); }).detach();
    }
    void work() { for (int i; (i = next.fetch_add(1)) < n;) (*fn)(i); }
    void run() {
        for (;;) {
            sem.wait();
            int s = state.load(std::memory_order_acquire);
            bool in = false;
            while ((s & kOpen) && !(in = state.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel))) {}
            if (!in) continue;             // (too late: done without it)
            work();
            state.fetch_sub(1, std::memory_order_release);
        }
    }
};
Pool& pool() { static Pool* p = new Pool; return *p; }
} // namespace
int workerCount() { return pool().threads; }
void parallelFor(int n, const std::function<void(int)>& fn) {
    Pool& p = pool();
    if (n <= 0) return;
    if (!p.threads || n == 1) { for (int i = 0; i < n; ++i) fn(i); return; }
    p.n = n; p.fn = &fn; p.next.store(0, std::memory_order_relaxed);
    p.state.store(Pool::kOpen, std::memory_order_release);
    p.sem.post(std::min(p.threads, n - 1));
    p.work();
    p.state.fetch_and(~Pool::kOpen, std::memory_order_acq_rel);          // nobody joins any more
    while (p.state.load(std::memory_order_acquire)) std::this_thread::yield();   // those at it finish theirs
}
} // namespace slrr
