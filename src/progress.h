// A progress channel for long, silent stretches.
//
// Loading the game is about six seconds of total silence on a warm desktop:
// sixteen packs read off disk, then the whole city turned into batches. On a
// phone, over FUSE-backed storage with a cold cache, that same stretch is
// minutes - and for all of it the screen is black and the log says nothing,
// so a run that died and a run that is working look identical.
//
// Nothing is printed unless a sink is installed, so the desktop build's
// output stays byte-identical and the harnesses keep comparing.
#pragma once

namespace slrr {

// Installed by whoever wants to see progress. Called from the loading
// thread, so the sink must be safe to call from there.
typedef void (*ProgressSink)(const char* line);
void setProgressSink(ProgressSink sink);
bool progressWanted();

// printf-style. Cheap and does nothing at all when no sink is installed.
void progress(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

} // namespace slrr
