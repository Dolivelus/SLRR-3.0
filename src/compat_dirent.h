// <dirent.h>, for compilers that do not have one.
//
// MSVC is the only one that matters here: MinGW, Linux, macOS and the Android
// NDK all ship the real header, and this file just forwards to it. Nine call
// sites across four files read directories, and a shim is a far smaller
// change than rewriting them around FindFirstFile - which is all this is,
// with POSIX's names on the front.
//
// Only what the host actually uses: opendir, readdir, closedir, and d_name.
// No rewinddir, no seekdir, no d_type - adding them unused would be pretending
// this is a general-purpose implementation, and it is not.
#pragma once

#if !defined(_MSC_VER)

#include <dirent.h>

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

struct dirent {
    char d_name[MAX_PATH];
};

struct DIR {
    HANDLE           h = INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAA fd{};
    bool             pending = false;   // fd holds an entry not yet returned
    dirent           ent{};
};

inline DIR* opendir(const char* path) {
    if (!path || !*path) return nullptr;
    std::string pat = path;
    // FindFirstFile wants a wildcard, and tolerates a doubled separator.
    if (pat.back() != '\\' && pat.back() != '/') pat += '\\';
    pat += '*';
    DIR* d = new DIR();
    d->h = FindFirstFileA(pat.c_str(), &d->fd);
    if (d->h == INVALID_HANDLE_VALUE) { delete d; return nullptr; }
    d->pending = true;              // FindFirstFile already produced one
    return d;
}

inline struct dirent* readdir(DIR* d) {
    if (!d || d->h == INVALID_HANDLE_VALUE) return nullptr;
    if (!d->pending && !FindNextFileA(d->h, &d->fd)) return nullptr;
    d->pending = false;
    lstrcpynA(d->ent.d_name, d->fd.cFileName, MAX_PATH);
    return &d->ent;
}

inline int closedir(DIR* d) {
    if (!d) return -1;
    if (d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    delete d;
    return 0;
}

#endif
