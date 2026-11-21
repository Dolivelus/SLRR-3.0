#include "progress.h"

#include <cstdarg>
#include <cstdio>

namespace slrr {

namespace { ProgressSink g_sink = nullptr; }

void setProgressSink(ProgressSink sink) { g_sink = sink; }
bool progressWanted() { return g_sink != nullptr; }

void progress(const char* fmt, ...) {
    ProgressSink s = g_sink;
    if (!s) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    s(buf);
}

} // namespace slrr
