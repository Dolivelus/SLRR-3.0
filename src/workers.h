// A few threads that stand by for work the engine's thread hands out within a frame: parallelFor
// runs fn(0) .. fn(n - 1) on them and on the caller, and comes back when all are done. The work
// must not run engine code (one thread at a time may): only plain reading and computing.
#pragma once
#include <functional>
namespace slrr {
// the threads beside the caller: SLRR_WORKERS=N, else the cores less two (the engine's, GL's), at most 6
int workerCount();
void parallelFor(int n, const std::function<void(int)>& fn);
}
