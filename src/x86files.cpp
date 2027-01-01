// Win32 file calls made by translated engine code, answered from the game
// folder: paths are relative to it (the engine runs with it as the current
// directory), use either separator and are matched case-insensitively, as
// the Windows file system does.
#include "x86host.h"
#include "texture.h"
#include "audio.h"
#include "x86verify.h"
#include "compat_dirent.h"
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <set>
#include <unordered_map>
#include <vector>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

namespace slrr {
namespace x86 {

namespace {
std::string gRoot = ".";
std::mutex gMu;
struct OpenFile { FILE* f = nullptr; std::string path; bool readOnly = false; };
struct Find { std::vector<std::string> names; std::vector<bool> dirs; size_t at = 0; };
std::map<uint32_t, OpenFile> gFiles;
std::map<uint32_t, Find> gFinds;
std::map<uint32_t, uint32_t> gMaps;   // mapping -> file handle
uint32_t gNextHandle = 0x1000;

// Folder listings, cached. Windows ignores case and this file system may not, so a path is found
// component by component in its folders' listings. Listing a folder every time took most of a
// load on Android (thousands of opens and probes, a folder read for each part of each path, all
// of it for a file that is not there), where the PC needs one stat. A listing is read once and
// forgotten when something in that folder is made, removed or renamed (dirChanged).
struct DirEnt { std::string name; bool dir = false; };
struct DirList { std::vector<DirEnt> ents; std::unordered_map<std::string, size_t> byLower; };
std::mutex gDirMu;
std::unordered_map<std::string, std::shared_ptr<const DirList>> gDirs;   // (a null entry: no such folder)
std::atomic<uint64_t> gDirScans{0}, gDirNs{0};
std::string lowered(const std::string& s) { std::string l = s; for (char& c : l) c = (char)std::tolower((unsigned char)c); return l; }
std::shared_ptr<const DirList> listDir(const std::string& path) {
    {
        std::lock_guard<std::mutex> lk(gDirMu);
        auto it = gDirs.find(path);
        if (it != gDirs.end()) return it->second;
    }
    std::shared_ptr<DirList> l;
    const auto tList = std::chrono::steady_clock::now();
    if (DIR* d = opendir(path.c_str())) {
        l = std::make_shared<DirList>();
        while (dirent* de = readdir(d)) {
            DirEnt e; e.name = de->d_name;
            if (e.name == "." || e.name == "..") continue;
            bool known = false;
#if !defined(_WIN32) && defined(DT_DIR)
            if (de->d_type == DT_DIR) { e.dir = true; known = true; }
            else if (de->d_type == DT_REG) known = true;
#endif
            if (!known) { struct stat st; const std::string full = path + "/" + e.name; e.dir = stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
            l->byLower.emplace(lowered(e.name), l->ents.size());   // (the first of names that differ only in case, as before)
            l->ents.push_back(std::move(e));
        }
        closedir(d);
    }
    gDirScans++;
    gDirNs += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - tList).count();
    std::lock_guard<std::mutex> lk(gDirMu);
    gDirs[path] = l;
    return l;
}
// Whether path is there and a folder, from its folder's (cached) listing: one storage call fewer
// per open (resolve has already found the name in it). Windows: stat, as before.
bool statFast(const std::string& path, bool& isDir) {
#ifndef _WIN32
    const size_t sl = path.find_last_of('/');
    if (sl != std::string::npos) {
        if (const std::shared_ptr<const DirList> l = listDir(path.substr(0, sl))) {
            auto it = l->byLower.find(lowered(path.substr(sl + 1)));
            if (it == l->byLower.end() || l->ents[it->second].name != path.substr(sl + 1)) return false;
            isDir = l->ents[it->second].dir;
            return true;
        }
    }
#endif
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    isDir = S_ISDIR(st.st_mode);
    return true;
}
// Game files the engine closed, kept open for its next open of the same file: it opens and closes
// the same packs again and again (part.rpk ~400 times getting into the city), and on a phone's
// shared storage an open costs milliseconds. Forgotten when the file is written, removed or renamed.
struct Parked { std::string path; FILE* f; };
std::vector<Parked> gParked;   // (gMu) oldest first
const size_t kParkMax = 48;
FILE* unpark(const std::string& path) {
    for (size_t i = gParked.size(); i-- > 0;)
        if (gParked[i].path == path) { FILE* f = gParked[i].f; gParked.erase(gParked.begin() + (long)i); return f; }
    return nullptr;
}
void park(const std::string& path, FILE* f) {
    gParked.push_back({path, f});
    if (gParked.size() > kParkMax) { std::fclose(gParked.front().f); gParked.erase(gParked.begin()); }
}
void forgetParked(const std::string& path) { while (FILE* f = unpark(path)) std::fclose(f); }
// path was made, removed or renamed: its folder's listing (and its own, if it is a folder) is stale
void dirChanged(const std::string& path) {
    std::lock_guard<std::mutex> lk(gDirMu);
    gDirs.erase(path);
    const size_t sl = path.find_last_of('/');
    if (sl != std::string::npos) gDirs.erase(path.substr(0, sl));
}
thread_local uint32_t gLastError = 0;   // GetLastError (the engine decides on it: 3 makes it create the folders)

std::string cstr(M& m, uint32_t a) {
    std::string s;
    if (!a) return s;
    for (uint32_t i = 0; i < 1024; ++i) { char c = (char)m.r8(a + i); if (!c) break; s += c; }
    return s;
}

// Resolve a Windows path against the root, component by component, ignoring case.
// `wantNew`: the last component may not exist yet.
bool resolveIn(const std::string& gRoot, const std::string& win, std::string& out, bool wantNew) {
    std::string p = win;
    for (char& c : p) if (c == '\\') c = '/';
    if (p.size() > 1 && p[1] == ':') p = p.substr(2);       // drop a drive letter
    while (!p.empty() && (p[0] == '/' || (p[0] == '.' && p.size() > 1 && p[1] == '/'))) p = p.substr(p[0] == '/' ? 1 : 2);
    while (!p.empty() && p.back() == '/') p.pop_back();      // "save\\carrer\\x\\" names the directory
#ifdef _WIN32
    // the file system already ignores case: no need to look
    {
        out = p.empty() ? gRoot : gRoot + "/" + p;
        struct stat st;
        if (stat(out.c_str(), &st) == 0) return true;
        if (!wantNew) return false;
        const size_t sl = out.find_last_of('/');
        return sl == std::string::npos || stat(out.substr(0, sl).c_str(), &st) == 0;
    }
#endif
    std::string cur = gRoot;
    size_t b = 0;
    while (b <= p.size()) {
        size_t e = p.find('/', b);
        if (e == std::string::npos) e = p.size();
        std::string part = p.substr(b, e - b);
        const bool last = e >= p.size();
        if (!part.empty() && part != ".") {
            bool found = false;
            if (const std::shared_ptr<const DirList> l = listDir(cur)) {
                auto it = l->byLower.find(lowered(part));
                if (it != l->byLower.end()) { cur += "/" + l->ents[it->second].name; found = true; }
            }
            if (!found) {
                if (last && wantNew) cur += "/" + part;
                else return false;
            }
        }
        b = e + 1;
    }
    out = cur;
    return true;
}

// SLRR_WRITE_ROOT=DIR: whatever the game writes (the save folder, options) goes to DIR instead, and
// reads look there first, so several games can run from one folder at once (parallel test runs)
// without sharing a profile. A file changed in place is copied there first.
const std::string& writeRoot() { static const std::string w = std::getenv("SLRR_WRITE_ROOT") ? std::getenv("SLRR_WRITE_ROOT") : ""; return w; }

void makeDirs(const std::string& path) {   // every folder on the way to path (not path itself)
    for (size_t i = writeRoot().size() + 1; (i = path.find('/', i)) != std::string::npos; ++i) {
        const std::string d = path.substr(0, i);
#ifdef _WIN32
        const int r = mkdir(d.c_str());
#else
        const int r = mkdir(d.c_str(), 0755);
#endif
        if (r == 0) dirChanged(d);
    }
}

// A texture asked for by a name the install does not have, whose .ptx is there: the MWM install's
// frontend.rpk asks for frontend\textures\markers\Player_icon.png, Status_back.png, GPS_Dialog.png,
// symbol_damage.png, OpeningPic.dds and a few more, and ships only the .ptx (the converted texture).
// The engine then binds its default 4x4 half-transparent grey texture: the grey squares on the GPS
// (Delo: "alpha on the minimap"). The host decodes the .ptx and serves it in the format asked for
// (a PNG for .png, an uncompressed DDS for .dds), made once into a cache folder.
bool resolve(const std::string& win, std::string& out, bool wantNew = false, bool forWrite = false);
// A bone file (.bon: 9 text lines a bone, the first its name; .skl, the same for a render object's
// skeleton) whose lines end in LF alone. The mesh loader (0x501DC0) and the skeleton loader
// (0x531E90) cut each name line by two characters, the CR and the LF, so with LF
// endings it cuts the name's last letter: "bone00" and "bone01" both become "bone0", "Bip01 Spine"
// becomes "Bip01 Spin", no bone of the mesh finds its node, and every bone matrix is the root's or
// the identity. That was the shocks standing in the middle of the car, the driver drawn at the map's
// origin and the walkers sliding with still legs (Delo, #2 #6 #7). Every .bon in this install has LF
// endings (and every .skl). The host serves such a file with CRLF, from a copy made once in the
// cache folder.
static std::string cacheDir() {
#if defined(_WIN32)
    const char* t = std::getenv("TEMP");
    const std::string dir = std::string(t ? t : ".") + "\\slrr3-textures";
    mkdir(dir.c_str());
    return dir + "\\";
#else
    const char* t = std::getenv("TMPDIR");
    const std::string dir = std::string(t ? t : "/tmp") + "/slrr3-textures";
    mkdir(dir.c_str(), 0755);
    return dir + "/";
#endif
}
static void crlfStandIn(const std::string& win, std::string& path) {
    const size_t dot = win.find_last_of('.');
    if (dot == std::string::npos) return;
    std::string ext = win.substr(dot);
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext != ".bon" && ext != ".skl") return;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    std::vector<char> d;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
    std::fclose(f);
    bool bare = false;
    for (size_t i = 0; i < d.size() && !bare; ++i) bare = d[i] == '\n' && (i == 0 || d[i - 1] != '\r');
    if (!bare) return;
    std::string name = win;
    for (char& c : name) if (c == '\\' || c == '/' || c == ':') c = '_';
    const std::string cache = cacheDir() + std::to_string(d.size()) + "_" + name;
    struct stat st;
    if (stat(cache.c_str(), &st) != 0) {
        std::string out;
        out.reserve(d.size() + d.size() / 8);
        for (size_t i = 0; i < d.size(); ++i) { if (d[i] == '\n' && (i == 0 || d[i - 1] != '\r')) out += '\r'; out += d[i]; }
        FILE* w = std::fopen(cache.c_str(), "wb");
        if (!w) return;
        const bool ok = std::fwrite(out.data(), 1, out.size(), w) == out.size();
        std::fclose(w);
        if (!ok) return;
        static int told = 0;
        if (told++ < 3) std::fprintf(stderr, "[x86] %s has LF line ends: served with CRLF, as the loader reads it (and every other such file)\n", win.c_str());
    }
    path = cache;
}
// frontend.rpk names the paint mode's "paint whole parts" icon paint_spraypart_icon.pyx, a
// typo in the shipped data (the file is .ptx, and the texture loader goes by the extension): the
// button showed a grey square. The pack is served from a copy with the name put right (same
// length, nothing else moves).
static void packTypoStandIn(const std::string& win, std::string& path) {
    std::string low = win;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);
    const std::string tail = "frontend.rpk";
    if (low.size() < tail.size() || low.compare(low.size() - tail.size(), tail.size(), tail)) return;
    static std::mutex mu;
    static std::map<std::string, std::string> seen;   // (read once: the pack is opened often)
    std::lock_guard<std::mutex> lk(mu);
    { auto it = seen.find(path); if (it != seen.end()) { if (!it->second.empty()) path = it->second; return; } }
    std::string& memo = seen[path];
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    std::vector<char> d;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
    std::fclose(f);
    static const char bad[] = "paint_spraypart_icon.pyx";
    const size_t bl = sizeof bad - 1;
    bool any = false;
    for (size_t i = 0; i + bl <= d.size(); ++i)
        if (!std::memcmp(&d[i], bad, bl)) { d[i + bl - 2] = 't'; any = true; }
    if (!any) return;
    std::string name = win;
    for (char& c : name) if (c == '\\' || c == '/' || c == ':') c = '_';
    const std::string cache = cacheDir() + std::to_string(d.size()) + "_typo_" + name;
    struct stat st;
    if (stat(cache.c_str(), &st) != 0) {
        FILE* w = std::fopen(cache.c_str(), "wb");
        if (!w) return;
        const bool ok = std::fwrite(d.data(), 1, d.size(), w) == d.size();
        std::fclose(w);
        if (!ok) { std::remove(cache.c_str()); return; }
        std::fprintf(stderr, "[x86] %s: the paint mode's whole-part icon named .pyx, served as .ptx\n", win.c_str());
    }
    memo = cache;
    path = cache;
}
// The paint resolution. A part's paint is a texture of its own, saved with the career as a
// 256x256 JPEG beside the car (PlayerCar0.1, .2, ...) and loaded back at that size, so every
// stroke, fill and decal is drawn at 256x256. The engine takes the size from the texture itself
// everywhere (the fill quad, the decal projection, the work copy, the JPEG it saves), so a
// bigger skin is all it needs (a part painted for the first time: src/native/paint.cpp): a skin read from the save folder smaller than SLRR_PAINT_RES
// (default 1024; 0 leaves them as they are) is served scaled up, as a PNG, from a copy made once
// in the cache folder. What is painted on it stays at that size and is saved at it.
static int skinRes() {
    static const int r = [] {
        const char* e = std::getenv("SLRR_PAINT_RES");
#ifdef __ANDROID__
        const int usual = 1024;
#else
        const int usual = 2048;
#endif
        int v = e ? std::atoi(e) : usual;
        if (v != 0 && v != 512 && v != 1024 && v != 2048 && v != 4096) v = usual;
        return v;
    }();
    return r;
}
static void skinStandIn(const std::string& win, std::string& path) {
    const int res = skinRes();
    if (!res) return;
    std::string low = win;
    for (char& c : low) { c = (char)std::tolower((unsigned char)c); if (c == '/') c = '\\'; }
    if (low.compare(0, 5, "save\\") && low.find("\\save\\") == std::string::npos) return;
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || st.st_size < 4 || st.st_size > (16 << 20)) return;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    unsigned char sig[2] = {0, 0};
    const bool jpeg = std::fread(sig, 1, 2, f) == 2 && sig[0] == 0xFF && sig[1] == 0xD8;
    if (!jpeg) { std::fclose(f); return; }
    std::string name = win;
    for (char& c : name) if (c == '\\' || c == '/' || c == ':') c = '_';
    const std::string cache = cacheDir() + "paint" + std::to_string(res) + "_" + std::to_string((long long)st.st_size) + "_"
                            + std::to_string((long long)st.st_mtime) + "_" + name;
    static std::mutex mu;   // (two loaders on the same skin make it once)
    std::lock_guard<std::mutex> lk(mu);
    struct stat cs;
    if (stat(cache.c_str(), &cs) == 0) { std::fclose(f); path = cache; return; }
    std::vector<uint8_t> d((size_t)st.st_size);
    std::fseek(f, 0, SEEK_SET);
    const bool got = std::fread(d.data(), 1, d.size(), f) == d.size();
    std::fclose(f);
    if (!got) return;
    // its size first, from the frame header: a skin that is big enough already is not decoded for nothing
    uint32_t w = 0, h = 0;
    for (size_t i = 2; i + 9 < d.size() && d[i] == 0xFF;) {
        const uint8_t k = d[i + 1];
        if (k >= 0xC0 && k <= 0xC2) { h = d[i + 5] << 8 | d[i + 6]; w = d[i + 7] << 8 | d[i + 8]; break; }
        i += 2 + ((size_t)d[i + 2] << 8 | d[i + 3]);
    }
    if (w >= (uint32_t)res) return;
    Image src;
    if (!decodeJpeg(d.data(), d.size(), src, nullptr) || !src.ok()) return;
    w = src.width; h = src.height;
    // a part's skin: square, a power of two, smaller than asked
    if (w != h || (w & (w - 1)) || w < 16 || w >= (uint32_t)res) return;
    Image big;
    big.width = big.height = (uint32_t)res;
    big.rgba.resize((size_t)res * res * 4);
    const double k = (double)w / res;
    for (int y = 0; y < res; ++y) {
        const double sy = (y + 0.5) * k - 0.5;
        const int y0 = sy < 0 ? 0 : (int)sy, y1 = y0 + 1 < (int)h ? y0 + 1 : (int)h - 1;
        const double fy = sy < 0 ? 0 : sy - y0;
        for (int x = 0; x < res; ++x) {
            const double sx = (x + 0.5) * k - 0.5;
            const int x0 = sx < 0 ? 0 : (int)sx, x1 = x0 + 1 < (int)w ? x0 + 1 : (int)w - 1;
            const double fx = sx < 0 ? 0 : sx - x0;
            const uint8_t* a = &src.rgba[((size_t)y0 * w + x0) * 4];
            const uint8_t* b = &src.rgba[((size_t)y0 * w + x1) * 4];
            const uint8_t* c = &src.rgba[((size_t)y1 * w + x0) * 4];
            const uint8_t* e = &src.rgba[((size_t)y1 * w + x1) * 4];
            uint8_t* o = &big.rgba[((size_t)y * res + x) * 4];
            for (int ch = 0; ch < 4; ++ch) {
                const double v = (a[ch] * (1 - fx) + b[ch] * fx) * (1 - fy) + (c[ch] * (1 - fx) + e[ch] * fx) * fy;
                o[ch] = (uint8_t)(v + 0.5);
            }
        }
    }
    const std::string tmp = cache + ".part";
    if (!writePng(tmp, big)) { std::remove(tmp.c_str()); return; }
    std::remove(cache.c_str());
    if (std::rename(tmp.c_str(), cache.c_str()) != 0) { std::remove(tmp.c_str()); return; }
    static std::atomic<int> told{0};
    if (told++ < 3) std::fprintf(stderr, "[x86] %s: a %ux%u paint skin, served at %dx%d (SLRR_PAINT_RES)\n", win.c_str(), w, h, res, res);
    path = cache;
}
// Sound in OGG, MP3 and WAV. The engine reads 8- and 16-bit PCM WAV only: its effects through its
// own RIFF reader, its music with mmio (".wav"; ".mp3" through a decoder of its own; anything else
// was DirectShow's). A sound file the engine opens that is OGG or MP3 (whatever its name), or a WAV
// in another format (24/32-bit, float, extensible, more channels), is served as 16-bit PCM WAV
// decoded once into the cache folder (audioToWav16). A ".wav" that is not there is taken from an
// ".ogg" or ".mp3" of the same name, so a mod's rpk can keep naming .wav; and a music folder lists
// its .ogg and .mp3 files with ".wav" added, so the engine's music player takes them as WAV.
static bool soundName(const std::string& win) {
    std::string low = win;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);
    const size_t n = low.size();
    return n > 4 && (!low.compare(n - 4, 4, ".wav") || !low.compare(n - 4, 4, ".ogg") || !low.compare(n - 4, 4, ".mp3"));
}
static bool soundSibling(const std::string& win, std::string& path) {
    std::string low = win;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);
    if (low.size() < 5 || low.compare(low.size() - 4, 4, ".wav")) return false;
    const std::string base = win.substr(0, win.size() - 4);
    std::string lb = low.substr(0, low.size() - 4);
    // "song.ogg.wav", the name a music folder lists an OGG under
    if (lb.size() > 4 && (!lb.compare(lb.size() - 4, 4, ".ogg") || !lb.compare(lb.size() - 4, 4, ".mp3")) && resolve(base, path)) return true;
    for (const char* e : {".ogg", ".mp3", ".OGG", ".MP3"}) if (resolve(base + e, path)) return true;
    return false;
}
static void soundStandIn(const std::string& win, std::string& path) {
    if (!soundName(win)) return;
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || st.st_size < 12) return;
    uint8_t head[16] = {0};
    {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return;
        const size_t got = std::fread(head, 1, sizeof head, f);
        std::fclose(f);
        const int kind = audioKind(head, got);
        if (!kind) return;
        if (kind == 1) {
            // a WAV: only one the engine cannot read is converted (checked from its fmt chunk below)
        }
    }
    std::string name = win;
    for (char& c : name) if (c == '\\' || c == '/' || c == ':') c = '_';
    const std::string cache = cacheDir() + "snd_" + std::to_string((long long)st.st_size) + "_" + std::to_string((long long)st.st_mtime) + "_" + name + ".wav";
    static std::mutex mu;
    static std::map<std::string, bool> plain;   // WAVs found readable as they are
    std::lock_guard<std::mutex> lk(mu);
    if (plain.count(cache)) return;
    struct stat cs;
    if (stat(cache.c_str(), &cs) == 0) { path = cache; return; }
    std::string what;
    const std::string tmp = cache + ".part";
    if (!audioToWav16(path, tmp, &what)) {
        std::remove(tmp.c_str());
        if (what != "WAV the engine reads as it is") std::fprintf(stderr, "[x86] %s: %s, left as it is\n", win.c_str(), what.c_str());
        plain[cache] = true;
        return;
    }
    std::remove(cache.c_str());
    if (std::rename(tmp.c_str(), cache.c_str()) != 0) { std::remove(tmp.c_str()); return; }
    static int told = 0;
    if (told++ < 20) std::fprintf(stderr, "[x86] %s: %s, served as 16-bit WAV\n", win.c_str(), what.c_str());
    path = cache;
}
static bool ptxStandIn(const std::string& win, std::string& out) {
    const size_t dot = win.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = win.substr(dot);
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext != ".png" && ext != ".dds") return false;
    std::string ptx;
    if (!resolve(win.substr(0, dot) + ".ptx", ptx, false, false)) return false;
    std::string name = win;
    for (char& c : name) if (c == '\\' || c == '/' || c == ':') c = '_';
#if defined(_WIN32)
    const char* t = std::getenv("TEMP");
    const std::string dir = std::string(t ? t : ".") + "\\slrr3-textures";
    mkdir(dir.c_str());
    const std::string cache = dir + "\\" + name;
#else
    const char* t = std::getenv("TMPDIR");
    const std::string dir = std::string(t ? t : "/tmp") + "/slrr3-textures";
    mkdir(dir.c_str(), 0755);
    const std::string cache = dir + "/" + name;
#endif
    struct stat st;
    if (stat(cache.c_str(), &st) == 0) { out = cache; return true; }
    TextureFile tf;
    std::string err;
    if (!loadPtx(ptx, tf, &err) || !tf.ok()) {
        std::fprintf(stderr, "[x86] %s: no such file, and its .ptx would not decode (%s)\n", win.c_str(), err.c_str());
        return false;
    }
    const Image& im = tf.levels[0].image;
    bool ok = false;
    if (ext == ".png") ok = writePng(cache, im);
    else {
        // DDS, A8R8G8B8, one level
        FILE* f = std::fopen(cache.c_str(), "wb");
        if (f) {
            uint32_t h[32] = {0};
            h[0] = 0x20534444; h[1] = 124; h[2] = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000; h[3] = im.height; h[4] = im.width;
            h[5] = im.width * 4; h[19] = 32; h[20] = 0x41; h[22] = 32;
            h[23] = 0x00ff0000; h[24] = 0x0000ff00; h[25] = 0x000000ff; h[26] = 0xff000000; h[27] = 0x1000;
            std::vector<uint8_t> bgra(im.rgba.size());
            for (size_t i = 0; i + 3 < im.rgba.size(); i += 4) { bgra[i] = im.rgba[i + 2]; bgra[i + 1] = im.rgba[i + 1]; bgra[i + 2] = im.rgba[i]; bgra[i + 3] = im.rgba[i + 3]; }
            ok = std::fwrite(h, 4, 32, f) == 32 && std::fwrite(bgra.data(), 1, bgra.size(), f) == bgra.size();
            std::fclose(f);
        }
    }
    if (!ok) { std::fprintf(stderr, "[x86] %s: could not write its stand-in %s\n", win.c_str(), cache.c_str()); return false; }
    std::fprintf(stderr, "[x86] %s is not in the install: made from its .ptx (%ux%u)\n", win.c_str(), im.width, im.height);
    out = cache;
    return true;
}

bool resolve(const std::string& win, std::string& out, bool wantNew, bool forWrite) {
    const std::string& w = writeRoot();
    if (w.empty()) return resolveIn(gRoot, win, out, wantNew);
    if (resolveIn(w, win, out, false)) return true;            // written in this run already
    // the save folder only ever comes from the write root (a run starts from its own copy,
    // checks\save-template, not from whatever profiles the game folder has)
    std::string lw = win;
    for (char& c : lw) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    while (!lw.empty() && (lw[0] == '/' || lw[0] == '.')) lw.erase(0, 1);
    if (lw == "save" || lw.compare(0, 5, "save/") == 0) return (wantNew || forWrite) && resolveIn(w, win, out, true);
    std::string base;
    const bool inBase = resolveIn(gRoot, win, base, false);
    if (!forWrite && !wantNew) { out = base; return inBase; }
    // goes to the write root: the folder on the way has to exist in either
    std::string rel;
    if (inBase) rel = base.substr(gRoot.size());
    else {
        if (!resolveIn(gRoot, win, base, true) && !resolveIn(w, win, out, true)) return false;
        rel = base.compare(0, gRoot.size(), gRoot) == 0 ? base.substr(gRoot.size()) : out.substr(w.size());
    }
    out = w + rel;
    makeDirs(out);
    struct stat st;
    if (inBase && forWrite && stat(base.c_str(), &st) == 0 && !S_ISDIR(st.st_mode))
        if (FILE* fi = std::fopen(base.c_str(), "rb")) {   // changed in place: start from the game's copy
            if (FILE* fo = std::fopen(out.c_str(), "wb")) { char buf[65536]; size_t r; while ((r = std::fread(buf, 1, sizeof buf, fi)) > 0) std::fwrite(buf, 1, r, fo); std::fclose(fo); }
            std::fclose(fi);
            dirChanged(out);
        }
    return true;
}

bool wildMatch(const char* pat, const char* s) {
    if (!*pat) return !*s;
    if (*pat == '*') { for (;; ++s) { if (wildMatch(pat + 1, s)) return true; if (!*s) return false; } }
    if (!*s) return false;
    if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*s)) return wildMatch(pat + 1, s + 1);
    return false;
}

void fillFind(M& m, uint32_t data, const Find& f) {
    std::memset(m.p(data), 0, 320);
    m.w32(data, f.dirs[f.at] ? 0x10 : 0x80);                 // dwFileAttributes
    std::string n = f.names[f.at];
    if (n.size() > 259) n.resize(259);
    std::memcpy(m.p(data + 44), n.c_str(), n.size() + 1);     // cFileName
}
} // namespace

// The frame limit chosen in the game's options (OptionsDialog, save/game/frame_limit: a file of the
// engine's File class, "SDAT" and 4 bytes, then one int): frames a second, 0 as the monitor (vsync),
// -1 none; -2 when the file is not there. Read when first asked and when the game has written it.
static std::atomic<int> gFrameLimit{-3};
static void readFrameLimit() {
    std::string path;
    int v = -2;
    if (resolve("save\\game\\frame_limit", path))
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            unsigned char b[12];
            if (std::fread(b, 1, 12, f) == 12 && !std::memcmp(b, "SDAT", 4)) {
                const int32_t n = (int32_t)(b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24);
                if (n == 0 || n == -1 || (n >= 20 && n <= 1000)) v = n;
            }
            std::fclose(f);
        }
    if (v == -2 && gFrameLimit.load() != -3) return;   // (being written: the File class closes it twice)
    if (v != gFrameLimit.exchange(v)) std::fprintf(stderr, v == -2 ? "[engine] frame limit: not set in the options\n" : v == 0 ? "[engine] frame limit: the monitor's\n" : v < 0 ? "[engine] frame limit: off\n" : "[engine] frame limit: %d\n", v);
}
int paintRes() { return skinRes(); }
int frameLimit() {
    if (gFrameLimit.load() == -3) { CheckedLock lk(gMu); if (gFrameLimit.load() == -3) readFrameLimit(); }
    return gFrameLimit.load();
}

void setGameRoot(const std::string& root) { gRoot = root; }
const std::string& gameRoot() { return gRoot; }

// SLRR_FILE_STATS=1: the file calls by kind, how many and how long they took (resolving the path
// included), and the bytes read; at exit (fileStatsDump).
struct FileStat { uint64_t n = 0; double ms = 0; uint64_t bytes = 0; };
// (read on first use: on Android launch.cfg's settings are put in place after static start-up)
bool fileStatsOn() { static const bool on = std::getenv("SLRR_FILE_STATS") != nullptr; return on; }
std::mutex gFileStatMu;
std::map<std::string, FileStat> gFileStat;
struct FileStatScope {
    const char* name; std::chrono::steady_clock::time_point t0; uint64_t bytes = 0;
    explicit FileStatScope(const char* n) : name(n), t0(std::chrono::steady_clock::now()) {}
    ~FileStatScope() {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard<std::mutex> lk(gFileStatMu);
        FileStat& f = gFileStat[name]; f.n++; f.ms += ms; f.bytes += bytes;
    }
};
std::atomic<uint64_t> gOpens{0}, gReads{0}, gReadBytes{0}, gFileNs{0};
void fileCounters(uint64_t& opens, uint64_t& reads, uint64_t& bytes) { opens = gOpens; reads = gReads; bytes = gReadBytes; }
// for the [load] stall lines: time in file calls, folders listed
void fileTimes(double& ms, uint64_t& scans) { ms = gFileNs / 1e6; scans = gDirScans; }
double listingMs() { return gDirNs / 1e6; }
struct FileTime {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~FileTime() { gFileNs += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(); }
};
void fileStatsDump() {
    if (!fileStatsOn()) return;
    std::lock_guard<std::mutex> lk(gFileStatMu);
    for (auto& kv : gFileStat)
        std::fprintf(stderr, "[file] %s x%llu, %.0f ms, %.1f MB\n", kv.first.c_str(), (unsigned long long)kv.second.n, kv.second.ms, kv.second.bytes / 1048576.0);
}

// Returns true if `name` was a file call it answered.
bool hostReadPath(const std::string& win, std::string& path) {
    if (!resolve(win, path) && !ptxStandIn(win, path) && !soundSibling(win, path)) return false;
    crlfStandIn(win, path);
    packTypoStandIn(win, path);
    skinStandIn(win, path);
    soundStandIn(win, path);
    return true;
}

bool fileImport(M& m, const char* name) {
    std::unique_ptr<FileStatScope> fstat;
    // A side-by-side check (x86verify) runs the call twice and puts memory back, but not a file:
    // a write, a read or a seek would happen twice. The check gives up and the call runs once.
    static const char* const kEffects[] = {"CreateFileA", "ReadFile", "WriteFile", "SetFilePointer", "CloseHandle",
        "FlushFileBuffers", "CreateDirectoryA", "DeleteFileA", "FindFirstFileA", "FindNextFileA", "FindClose",
        "SetCurrentDirectoryA", "SetFileTime", "CreateFileMappingA", "MapViewOfFile", "UnmapViewOfFile",
        "SetEndOfFile", "CopyFileA", "MoveFileA"};
    bool fileCall = false;
    for (const char* e : kEffects) if (!std::strcmp(name, e)) { verifyEffect(); fileCall = true; if (fileStatsOn()) fstat.reset(new FileStatScope(e)); break; }
    if (!fileCall) fileCall = !std::strcmp(name, "GetFileAttributesA") || !std::strcmp(name, "GetFileSize");
    std::unique_ptr<FileTime> ftime;
    if (fileCall) ftime.reset(new FileTime);
    if (fileStatsOn() && !fstat)
        for (const char* e : {"GetFileAttributesA", "GetFileSize", "GetFileTime", "GetFullPathNameA"})
            if (!std::strcmp(name, e)) { fstat.reset(new FileStatScope(e)); break; }
    auto arg = [&](int i) { return m.r32(m.esp + 4 + 4 * i); };
    auto done = [&](uint32_t ret, int nargs) { m.eax = ret; m.esp += 4 + 4 * nargs; return true; };
    CheckedLock lk(gMu);
    if (!std::strcmp(name, "GetLastError")) { m.eax = gLastError; m.esp += 4; return true; }
    if (!std::strcmp(name, "SetLastError")) { gLastError = arg(0); return done(0, 1); }
    if (!std::strcmp(name, "CreateFileA")) {
        const std::string win = cstr(m, arg(0));
        const uint32_t access = arg(1), disp = arg(4);
        const bool write = (access & 0x40000000u) != 0;
        std::string path;
        if (std::getenv("X86_FILE_TRACE")) std::fprintf(stderr, "[x86] CreateFile %s%s disp %u\n", win.c_str(), write ? " (write)" : "", disp);
        // what Windows says when it fails: 2 file not found, 3 a folder on the way is missing
        auto fail = [&](uint32_t err) {
            if (std::getenv("X86_FILE_TRACE")) std::fprintf(stderr, "[x86]   -> failed (error %u)\n", err);
            gLastError = err; return done(0xffffffffu, 7);
        };
        const bool creates = disp == 1 || disp == 2 || disp == 4;   // CREATE_NEW, CREATE_ALWAYS, OPEN_ALWAYS
        if (!resolve(win, path, creates, write) && !(!write && !creates && (ptxStandIn(win, path) || soundSibling(win, path)))) {
            std::string parent = win;
            for (char& c : parent) if (c == '/') c = '\\';
            const size_t sl = parent.find_last_of('\\');
            std::string dummy;
            return fail(sl != std::string::npos && !resolve(parent.substr(0, sl), dummy) ? 3 : 2);
        }
        if (!write && !creates) crlfStandIn(win, path);
        if (!write && !creates) packTypoStandIn(win, path);
        if (!write && !creates) skinStandIn(win, path);
        if (!write && !creates) soundStandIn(win, path);
        if (!write && !creates)
            if (FILE* pf = unpark(path)) {   // opened before and kept: from the start again
                std::clearerr(pf); std::fseek(pf, 0, SEEK_SET);
                gLastError = 0;
                const uint32_t h = gNextHandle += 4;
                gFiles[h] = {pf, path, true};
                gOpens++;
                return done(h, 7);
            }
        if (write) forgetParked(path);
        bool isDir = false;
        const bool exists = statFast(path, isDir);
        if (exists && isDir) return fail(5);
        if (!exists && (disp == 3 || disp == 5)) return fail(2);
        if (exists && disp == 1) return fail(80);
        const char* mode = !write ? "rb" : (disp == 2 || disp == 5 || !exists) ? "wb" : "r+b";
        FILE* f = std::fopen(path.c_str(), mode);
        if (!f) return fail(5);
        if (!exists) dirChanged(path);
        // reads through a 64 KB buffer: the C library's own is 1 KB on Android, and the engine
        // reads its files in small pieces
        if (!write) std::setvbuf(f, nullptr, _IOFBF, 65536);
        if (exists && (disp == 2 || disp == 4)) gLastError = 183; else gLastError = 0;
        const uint32_t h = gNextHandle += 4;
        gFiles[h] = {f, path, !write};
        gOpens++;
        return done(h, 7);
    }
    if (!std::strcmp(name, "ReadFile")) {
        auto it = gFiles.find(arg(0));
        const uint32_t buf = arg(1), n = arg(2), outp = arg(3);
        if (it == gFiles.end()) { if (outp) m.w32(outp, 0); return done(0, 5); }
        const size_t r = std::fread(m.p(buf), 1, n, it->second.f);
        if (outp) m.w32(outp, (uint32_t)r);
        if (fstat) fstat->bytes = r;
        gReads++; gReadBytes += r;
        return done(1, 5);
    }
    if (!std::strcmp(name, "WriteFile")) {
        auto it = gFiles.find(arg(0));
        const uint32_t buf = arg(1), n = arg(2), outp = arg(3);
        if (it == gFiles.end()) { if (outp) m.w32(outp, 0); return done(0, 5); }
        const size_t r = std::fwrite(m.p(buf), 1, n, it->second.f);
        if (outp) m.w32(outp, (uint32_t)r);
        return done(1, 5);
    }
    if (!std::strcmp(name, "SetFilePointer")) {
        auto it = gFiles.find(arg(0));
        if (it == gFiles.end()) return done(0xffffffffu, 4);
        const int32_t lo = (int32_t)arg(1); const uint32_t hip = arg(2), method = arg(3);
        int64_t off = lo;
        if (hip) off = (int64_t)(((uint64_t)m.r32(hip) << 32) | (uint32_t)lo);
        std::fseek(it->second.f, (long)off, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
        const long pos = std::ftell(it->second.f);
        if (hip) m.w32(hip, 0);
        return done((uint32_t)pos, 4);
    }
    if (!std::strcmp(name, "GetFileSize")) {
        auto it = gFiles.find(arg(0));
        if (it == gFiles.end()) return done(0xffffffffu, 2);
        const long cur = std::ftell(it->second.f);
        std::fseek(it->second.f, 0, SEEK_END);
        const long sz = std::ftell(it->second.f);
        std::fseek(it->second.f, cur, SEEK_SET);
        if (arg(1)) m.w32(arg(1), 0);
        return done((uint32_t)sz, 2);
    }
    if (!std::strcmp(name, "CloseHandle")) {
        auto it = gFiles.find(arg(0));
        if (it != gFiles.end()) {
            const bool limit = !it->second.readOnly && it->second.path.size() > 12 && !it->second.path.compare(it->second.path.size() - 12, 12, "/frame_limit");
            if (it->second.readOnly) park(it->second.path, it->second.f); else std::fclose(it->second.f);
            gFiles.erase(it);
            if (limit) readFrameLimit();
        }
        return done(1, 1);
    }
    if (!std::strcmp(name, "FlushFileBuffers")) {
        auto it = gFiles.find(arg(0));
        if (it != gFiles.end()) std::fflush(it->second.f);
        return done(1, 1);
    }
    if (!std::strcmp(name, "GetFileAttributesA")) {
        std::string path;
        if (!resolve(cstr(m, arg(0)), path)) return done(0xffffffffu, 1);
        bool isDir = false;
        if (!statFast(path, isDir)) return done(0xffffffffu, 1);
        return done(isDir ? 0x10u : 0x80u, 1);
    }
    if (!std::strcmp(name, "CreateDirectoryA")) {
        std::string path;
        if (std::getenv("X86_FILE_TRACE")) std::fprintf(stderr, "[x86] CreateDirectory %s\n", cstr(m, arg(0)).c_str());
        if (!resolve(cstr(m, arg(0)), path, true, true)) { gLastError = 3; return done(0, 2); }
        struct stat st;
        if (stat(path.c_str(), &st) == 0) { gLastError = 183; return done(0, 2); }   // ERROR_ALREADY_EXISTS
#ifdef _WIN32
        const int r = mkdir(path.c_str());
#else
        const int r = mkdir(path.c_str(), 0755);
#endif
        if (r != 0) { gLastError = 5; return done(0, 2); }
        dirChanged(path);
        return done(1, 2);
    }
    if (!std::strcmp(name, "DeleteFileA")) {
        std::string path;
        if (resolve(cstr(m, arg(0)), path) && (writeRoot().empty() || path.compare(0, writeRoot().size(), writeRoot()) == 0)) { forgetParked(path); std::remove(path.c_str()); dirChanged(path); }
        return done(1, 1);
    }
    if (!std::strcmp(name, "FindFirstFileA")) {
        std::string pat = cstr(m, arg(0));
        for (char& c : pat) if (c == '\\') c = '/';
        const size_t sl = pat.find_last_of('/');
        const std::string dir = sl == std::string::npos ? "" : pat.substr(0, sl);
        const std::string mask = sl == std::string::npos ? pat : pat.substr(sl + 1);
        Find f;
        // the game's folder and, with SLRR_WRITE_ROOT, the run's own: both listed (a run template that
        // carries one patched script in sl/Scripts/game must not hide the package's other classes)
        std::vector<std::string> paths;
        std::string path;
        if (resolveIn(gRoot, dir, path, false)) paths.push_back(path);
        if (!writeRoot().empty() && resolveIn(writeRoot(), dir, path, false) && (paths.empty() || path != paths[0])) paths.push_back(path);
        std::set<std::string> seen;
        for (const std::string& pth : paths) {
            // (with "." and "..", which the listing leaves out, where readdir gave them)
            const std::shared_ptr<const DirList> l = listDir(pth);
            if (!l) continue;
            for (const char* dot : {".", ".."})
                if (wildMatch(mask.c_str(), dot) && seen.insert(dot).second) { f.names.push_back(dot); f.dirs.push_back(true); }
            // a music folder's .ogg and .mp3 listed as WAV ("song.ogg.wav": see soundStandIn)
            const bool music = lowered(dir).find("music") != std::string::npos;
            for (const DirEnt& e : l->ents) {
                std::string nm = e.name;
                if (music && !e.dir && nm.size() > 4) {
                    const std::string ext = lowered(nm.substr(nm.size() - 4));
                    if (ext == ".ogg" || ext == ".mp3") nm += ".wav";
                }
                if (!wildMatch(mask.c_str(), nm.c_str())) continue;
                if (!seen.insert(lowered(nm)).second) continue;
                f.names.push_back(nm); f.dirs.push_back(e.dir);
            }
        }
        if (f.names.empty()) return done(0xffffffffu, 2);
        const uint32_t h = gNextHandle += 4;
        fillFind(m, arg(1), f);
        gFinds[h] = f;
        return done(h, 2);
    }
    if (!std::strcmp(name, "FindNextFileA")) {
        auto it = gFinds.find(arg(0));
        if (it == gFinds.end() || it->second.at + 1 >= it->second.names.size()) return done(0, 2);
        it->second.at++;
        fillFind(m, arg(1), it->second);
        return done(1, 2);
    }
    if (!std::strcmp(name, "FindClose")) { gFinds.erase(arg(0)); return done(1, 1); }
    if (!std::strcmp(name, "GetCurrentDirectoryA")) {
        const uint32_t n = arg(0), buf = arg(1);
        const char* d = "C:\\SLRR";
        if (buf && n > std::strlen(d)) std::memcpy(m.p(buf), d, std::strlen(d) + 1);
        return done((uint32_t)std::strlen(d), 2);
    }
    if (!std::strcmp(name, "SetCurrentDirectoryA")) return done(1, 1);
    if (!std::strcmp(name, "GetFileTime")) {
        for (int i = 1; i <= 3; ++i) if (arg(i)) { m.w32(arg(i), 0x2a8a8000u); m.w32(arg(i) + 4, 0x01c6f0a0u); }   // 2006-11-01
        return done(1, 4);
    }
    if (!std::strcmp(name, "SetFileTime")) return done(1, 4);
    if (!std::strcmp(name, "CreateFileMappingA")) {
        // a mapping remembers its file; MapViewOfFile copies the bytes in
        auto it = gFiles.find(arg(0));
        if (it == gFiles.end()) return done(0, 6);
        const uint32_t h = gNextHandle += 4;
        gMaps[h] = arg(0);
        return done(h, 6);
    }
    if (!std::strcmp(name, "MapViewOfFile")) {
        auto mi = gMaps.find(arg(0));
        if (mi == gMaps.end()) return done(0, 5);
        auto it = gFiles.find(mi->second);
        if (it == gFiles.end()) return done(0, 5);
        FILE* f = it->second.f;
        const long cur = std::ftell(f);
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        const uint32_t off = arg(3);
        uint32_t n = arg(4) ? arg(4) : (uint32_t)(sz - (long)off);
        const uint32_t mem = space().heapAlloc(n ? n : 4);   // given back at UnmapViewOfFile
        std::fseek(f, (long)off, SEEK_SET);
        if (std::fread(m.p(mem), 1, n, f) != n) {}
        std::fseek(f, cur, SEEK_SET);
        return done(mem, 5);
    }
    if (!std::strcmp(name, "UnmapViewOfFile")) { space().heapFree(arg(0)); return done(1, 1); }
    if (!std::strcmp(name, "FileTimeToDosDateTime")) { if (arg(1)) m.w16(arg(1), 0x3561); if (arg(2)) m.w16(arg(2), 0); return done(1, 3); }
    if (!std::strcmp(name, "DosDateTimeToFileTime")) { if (arg(2)) { m.w32(arg(2), 0x2a8a8000u); m.w32(arg(2) + 4, 0x01c6f0a0u); } return done(1, 3); }
    if (!std::strcmp(name, "GetDriveTypeA")) return done(3, 1);
    if (!std::strcmp(name, "SetEndOfFile")) {
        auto it = gFiles.find(arg(0));
        if (it != gFiles.end()) { std::fflush(it->second.f); if (ftruncate(fileno(it->second.f), std::ftell(it->second.f)) != 0) {} }
        return done(1, 1);
    }
    if (!std::strcmp(name, "GetFullPathNameA")) {
        const std::string in = cstr(m, arg(0)); const uint32_t n = arg(1), buf = arg(2);
        const std::string out = "C:\\SLRR\\" + in;
        if (buf && n > out.size()) std::memcpy(m.p(buf), out.c_str(), out.size() + 1);
        if (arg(3)) m.w32(arg(3), 0);
        return done((uint32_t)out.size(), 4);
    }
    if (!std::strcmp(name, "CopyFileA") || !std::strcmp(name, "MoveFileA")) {
        std::string a, b;
        if (resolve(cstr(m, arg(0)), a, false, name[0] == 'M') && resolve(cstr(m, arg(1)), b, true, true)) {
            forgetParked(b);
            if (name[0] == 'M') { forgetParked(a); std::rename(a.c_str(), b.c_str()); dirChanged(a); }
            else if (FILE* fi = std::fopen(a.c_str(), "rb")) {
                if (FILE* fo = std::fopen(b.c_str(), "wb")) { char buf[65536]; size_t r; while ((r = std::fread(buf, 1, sizeof buf, fi)) > 0) std::fwrite(buf, 1, r, fo); std::fclose(fo); }
                std::fclose(fi);
            }
            dirChanged(b);
        }
        return done(1, name[0] == 'M' ? 2 : 3);
    }
    if (!std::strcmp(name, "GetModuleFileNameA")) {
        const uint32_t buf = arg(1), n = arg(2);
        const char* d = "C:\\SLRR\\Slrr_GI.exe";
        if (buf && n > std::strlen(d)) std::memcpy(m.p(buf), d, std::strlen(d) + 1);
        return done((uint32_t)std::strlen(d), 3);
    }
    return false;
}

} // namespace x86
} // namespace slrr
