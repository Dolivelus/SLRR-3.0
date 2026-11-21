#include "rpk.h"
#include <mutex>
#include "progress.h"
#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <map>
#include "compat_dirent.h"
#include <vector>
#include <sys/stat.h>

namespace slrr {

static std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
static std::string basenameOf(const std::string& p) {
    const size_t a = p.find_last_of("/\\");
    return a == std::string::npos ? p : p.substr(a + 1);
}

std::string RpkEntry::value(const std::string& key) const {
    size_t p = 0;
    while (p < body.size()) {
        size_t e = body.find_first_of("\r\n", p);
        if (e == std::string::npos) e = body.size();
        const std::string line = body.substr(p, e - p);
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0
            && (line[key.size()] == ' ' || line[key.size()] == '\t')) {
            size_t v = key.size();
            while (v < line.size() && (line[v] == ' ' || line[v] == '\t')) v++;
            return line.substr(v);
        }
        p = (e < body.size()) ? e + 1 : body.size();
    }
    return std::string();
}

std::string RpkEntry::sourceFile() const { return value("sourcefile"); }

const RpkEntry* RpkPack::byId(uint32_t id) const {
    for (const RpkEntry& e : entries) if (e.id == id) return &e;
    return nullptr;
}

static uint32_t rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const unsigned char* p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

bool ResourceDB::loadPack(const std::string& path, std::string* err) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) { if (err) *err = "cannot open " + path; return false; }
    std::fseek(fp, 0, SEEK_END);
    const long n = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (n < 32) { std::fclose(fp); if (err) *err = path + ": too short"; return false; }
    std::vector<unsigned char> d((size_t)n);
    const size_t got = std::fread(d.data(), 1, (size_t)n, fp);
    std::fclose(fp);
    if (got != (size_t)n) { if (err) *err = path + ": short read"; return false; }

    if (std::memcmp(d.data(), "RPAK", 4) != 0) {
        if (err) *err = path + ": not RPAK";
        return false;
    }
    RpkPack pk;
    pk.path = path;
    pk.version = rd32(&d[4]);
    const uint32_t ndeps = rd32(&d[8]);
    if (ndeps > 256) { if (err) *err = path + ": implausible dependency count"; return false; }

    size_t p = 16;
    for (uint32_t i = 0; i < ndeps; i++) {
        if (p + 64 > d.size()) { if (err) *err = path + ": dependency table overruns"; return false; }
        const int slot = (int)(rd32(&d[p]) >> 16);
        const char* nm = (const char*)&d[p + 4];
        pk.deps.push_back({slot, std::string(nm, strnlen(nm, 60))});
        p += 64;
    }
    if (p + 16 > d.size()) { if (err) *err = path + ": no table header"; return false; }
    const uint32_t declared = rd32(&d[p + 4]);
    p += 16;

    while (p + 23 <= d.size() && pk.entries.size() < declared) {
        RpkEntry e;
        e.typeId = rd32(&d[p]);
        e.id     = rd32(&d[p + 4]);
        e.tag    = rd16(&d[p + 8]);
        std::memcpy(&e.scale, &d[p + 10], 4);
        const uint32_t off = rd32(&d[p + 14]);
        const uint32_t size = rd32(&d[p + 18]);
        const unsigned nl = d[p + 22];
        const size_t q = p + 23;
        if (nl == 0 || q + nl > d.size()) break;
        if (d[q + nl - 1] != 0) break;
        e.name.assign((const char*)&d[q], nl - 1);
        if (off > d.size() || (size_t)off + size > d.size()) break;
        e.body.assign((const char*)&d[off], size);
        e.bodyOff = off;
        e.bodySize = size;
        if (e.tag & 0x100) {
            const size_t b = q + nl;
            if (b + 48 > d.size()) break;
            e.hasBox = true;
            std::memcpy(e.boxCentre, &d[b], 12);
            std::memcpy(e.boxHalf, &d[b + 12], 12);
        }
        pk.entries.push_back(std::move(e));
        p = q + nl + ((rd16(&d[p + 8]) & 0x100) ? 48 : 0);
    }
    if (pk.entries.size() != declared) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "%s: header declares %u entries, parsed %zu",
                      path.c_str(), declared, pk.entries.size());
        if (err) *err = buf;
        return false;
    }
    pk.raw = std::move(d);
    byName_[lower(basenameOf(path))] = packs_.size();
    packs_.push_back(std::move(pk));
    return true;
}

static void walk(const std::string& dir, std::vector<std::string>& out) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    while (struct dirent* de = readdir(dp)) {
        const std::string nm = de->d_name;
        if (nm == "." || nm == "..") continue;
        const std::string full = dir + "/" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) walk(full, out);
        else if (nm.size() > 4 && lower(nm.substr(nm.size() - 4)) == ".rpk")
            out.push_back(full);
    }
    closedir(dp);
}

size_t ResourceDB::loadAll(const std::string& root) {
    // Loading the same tree twice appends every pack again and moves the
    // pack array, leaving every RpkPack* handed out so far dangling. The
    // career calls the city renderer mid-run, and that starts with a
    // loadAll of its own.
    static std::string loadedRoot;
    if (!packs().empty() && root == loadedRoot) return packs().size();
    loadedRoot = root;
    progress("scanning %s", root.c_str());
    std::vector<std::string> files;
    walk(root, files);
    std::sort(files.begin(), files.end());
    size_t ok = 0;
    for (size_t i = 0; i < files.size(); i++) {
        const std::string& f = files[i];
        // Reading the packs is the longest silent stretch of a load, and on
        // a phone it is where an out-of-memory kill would land. One line per
        // pack turns "it stopped" into "it stopped on maps.rpk".
        progress("pack %zu/%zu  %s", i + 1, files.size(),
                 basenameOf(f).c_str());
        std::string err;
        if (loadPack(f, &err)) ok++;
        else errors_.push_back(err);
    }
    progress("%zu packs, %zu entries", ok, entryCount());
    return ok;
}

size_t ResourceDB::entryCount() const {
    size_t n = 0;
    for (const RpkPack& p : packs_) n += p.entries.size();
    return n;
}

const RpkPack* ResourceDB::pack(const std::string& name) const {
    // A name with a directory in it says which of several same-named packs
    // is meant: every map has its own smallmap.rpk, and "maps\\city\\
    // smallmap.rpk" looked up by basename alone was test_track's.
    std::string want = lower(name);
    for (char& ch : want) if (ch == '\\') ch = '/';
    if (want.find('/') != std::string::npos) {
        while (!want.empty() && (want[0] == '/' || want[0] == '.')) want.erase(0, 1);
        for (const RpkPack& pk : packs_) {
            std::string have = lower(pk.path);
            for (char& ch : have) if (ch == '\\') ch = '/';
            if (have.size() >= want.size()
                && have.compare(have.size() - want.size(), want.size(), want) == 0
                && (have.size() == want.size() || have[have.size() - want.size() - 1] == '/'))
                return &pk;
        }
    }
    auto it = byName_.find(lower(basenameOf(name)));
    return it == byName_.end() ? nullptr : &packs_[it->second];
}

const RpkEntry* ResourceDB::resolve(const RpkPack& from, uint32_t rid,
                                    const RpkPack** inPack) const {
    const uint32_t slot = rid >> 16;
    const uint32_t id = rid & 0xFFFF;
    // 0 and 0xFFFF both mean "not a cross-pack reference" - the same two
    // special values readResID treats that way.
    const RpkPack* target = &from;
    if (slot != 0 && slot != 0xFFFF) {
        target = nullptr;
        for (const auto& dep : from.deps)
            if ((uint32_t)dep.first == slot) { target = pack(dep.second); break; }
        if (!target) return nullptr;
    }
    if (inPack) *inPack = target;
    return target->byId(id);
}

// Windows is case-insensitive; this install sits on a case-sensitive
// filesystem, so a record naming "frontend\meshes\box.SCX" will not be found
// by a literal open even though the engine finds it fine. Resolve each path
// component case-insensitively, which is what the engine effectively does.
namespace {
// basename (lowercased) -> the one file carrying it, or "" when several do.
std::map<std::string, std::string>& looseIndex(const std::string& root) {
    static std::map<std::string, std::string> idx;
    static bool built = false;
    if (built) return idx;
    built = true;
    std::vector<std::string> stack{root};
    while (!stack.empty()) {
        const std::string dir = stack.back();
        stack.pop_back();
        DIR* dp = opendir(dir.c_str());
        if (!dp) continue;
        while (struct dirent* de = readdir(dp)) {
            const std::string n = de->d_name;
            if (n == "." || n == "..") continue;
            const std::string full = dir + "/" + n;
            struct stat st;
            if (stat(full.c_str(), &st)) continue;
            if (S_ISDIR(st.st_mode)) { stack.push_back(full); continue; }
            const std::string key = lower(n);
            auto it = idx.find(key);
            if (it == idx.end()) idx.emplace(key, full);
            else if (it->second != full) it->second.clear();   // ambiguous
        }
        closedir(dp);
    }
    return idx;
}
} // namespace

size_t looseIndexSize() { return 0; }

// Which map an install-relative path belongs to, or "" for none. Anything
// under maps/<name>/ belongs to that map; maps/Addon_Maps/<name>/ to that
// add-on.
static std::string mapOwner(const std::string& p) {
    std::string s = lower(p);
    for (char& c : s) if (c == '\\') c = '/';
    const size_t m = s.find("maps/");
    if (m == std::string::npos) return std::string();
    size_t a = m + 5;
    if (s.compare(a, 11, "addon_maps/") == 0) a += 11;
    const size_t b = s.find('/', a);
    if (b == std::string::npos) return std::string();
    return s.substr(a, b - a);
}

std::string resolveAssetLoose(const std::string& root, const std::string& rel,
                              size_t* recovered) {
    std::string hit = resolveCaseInsensitive(root, rel);
    if (!hit.empty() || rel.empty()) return hit;
    size_t cut = rel.find_last_of("/\\");
    const std::string base = cut == std::string::npos ? rel : rel.substr(cut + 1);
    if (base.empty()) return std::string();
    auto& idx = looseIndex(root);
    auto it = idx.find(lower(base));
    if (it == idx.end() || it->second.empty()) return std::string();
    // A unique basename is not enough on its own. city.rpk names
    // maps\city\meshes\water.scx, the only other Water.SCX in the install
    // belongs to the Dead_Island add-on, and accepting it drops that map's
    // water plane into the middle of the city - a building-sized smear
    // across half the frame. An asset belonging to one map is never the
    // answer for another, so a candidate under a DIFFERENT map is refused.
    const std::string wantMap = mapOwner(rel);
    const std::string gotMap  = mapOwner(it->second);
    if (!gotMap.empty() && gotMap != wantMap) return std::string();
    // And even then it is OFF unless asked for, because a matching basename
    // is not a matching asset. city.rpk names maps\city\meshes\Wall_13.scx
    // and objects\meshes\walls\wall13\Wall_13.scx exists - but the
    // object-library copy is authored around its own origin while the map
    // copy carries world coordinates, so placing one at the other's
    // transform throws a building-sized white slab across the city. This is
    // why --fixpaths refuses city.rpk: there is nothing there it can safely
    // repoint. SLRR_LOOSE_PATHS=1 enables it for experiments.
    if (!getenv("SLRR_LOOSE_PATHS")) return std::string();
    if (recovered) (*recovered)++;
    return it->second;
}

// Resolving a Windows path on a case-sensitive filesystem means listing each
// directory and matching case-insensitively. Done naively - as this was - it
// is an opendir plus a full readdir PER PATH COMPONENT, PER CALL, and
// `cachedTexture` resolves before it checks its own cache, so even a hit pays
// for it. Across 10,168 placements that is tens of thousands of directory
// enumerations.
//
// On a desktop the kernel's dentry cache makes that almost free and it went
// unnoticed for the whole project. On Android it is catastrophic: external
// storage is served by a userspace FUSE daemon, every readdir is a round trip
// to it, and the load went from six seconds to over forty minutes.
//
// So each directory is enumerated once and each resolution is remembered.
// Nothing writes into the install while it is being read, so a listing cannot
// go stale underneath us during a run.
namespace {

std::mutex& pathCacheMutex() { static std::mutex m; return m; }

// directory -> (lowercased name -> name as it is actually spelled)
std::map<std::string, std::map<std::string, std::string>>& dirCache() {
    static std::map<std::string, std::map<std::string, std::string>> c;
    return c;
}

// root + rel -> resolved absolute path, or empty for "not there"
std::map<std::string, std::string>& resolveCache() {
    static std::map<std::string, std::string> c;
    return c;
}

size_t g_dirScans = 0;
size_t g_calls = 0;
size_t g_components = 0;

} // namespace

size_t pathCacheDirScans() { return g_dirScans; }
size_t pathCacheLookups() { return g_calls; }
size_t pathCacheComponents() { return g_components; }

void clearPathCache() {
    std::lock_guard<std::mutex> lk(pathCacheMutex());
    dirCache().clear();
    resolveCache().clear();
}

std::string resolveCaseInsensitive(const std::string& root, const std::string& rel) {
    std::lock_guard<std::mutex> lk(pathCacheMutex());

    g_calls++;
    const std::string key = root + "\x1f" + rel;
    auto& rc = resolveCache();
    auto hit = rc.find(key);
    if (hit != rc.end()) {
        // What the old code would have cost: one opendir + readdir per
        // component, every single time.
        for (char c : rel) if (c == '/' || c == '\\') g_components++;
        g_components++;
        return hit->second;
    }

    std::string path = root;
    std::string cur;
    std::vector<std::string> parts;
    for (size_t i = 0; i <= rel.size(); i++) {
        if (i == rel.size() || rel[i] == '/' || rel[i] == '\\') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else cur += rel[i];
    }

    auto& dc = dirCache();
    g_components += parts.size();
    for (const std::string& want : parts) {
        // "." and ".." never appear in a listing, so they have to be handled
        // before the lookup rather than matched by it.
        if (want == ".") continue;
        if (want == "..") {
            const size_t cut = path.find_last_of('/');
            if (cut != std::string::npos) path.resize(cut);
            continue;
        }
        auto dit = dc.find(path);
        if (dit == dc.end()) {
            std::map<std::string, std::string> names;
            if (DIR* dp = opendir(path.c_str())) {
                g_dirScans++;
                while (struct dirent* de = readdir(dp)) {
                    const std::string n = de->d_name;
                    if (n == "." || n == "..") continue;
                    // First spelling wins, which matches what the old
                    // readdir-and-break loop would have picked.
                    names.emplace(lower(n), n);
                }
                closedir(dp);
            }
            dit = dc.emplace(path, std::move(names)).first;
        }
        auto nit = dit->second.find(lower(want));
        if (nit == dit->second.end()) { rc.emplace(key, std::string()); return std::string(); }
        path += "/" + nit->second;
    }
    rc.emplace(key, path);
    return path;
}

std::vector<ResourceDB::Child>
ResourceDB::childrenOf(const RpkPack& parentPack, uint32_t parentId) const {
    std::vector<Child> out;
    if (!parentId) return out;
    for (const RpkPack& p : packs_) {
        for (const RpkEntry& e : p.entries) {
            if (!e.typeId) continue;
            const RpkPack* tp = nullptr;
            const RpkEntry* te = resolve(p, e.typeId, &tp);
            if (!te || tp != &parentPack || te->id != parentId) continue;
            if (&e == te) continue;                 // a type is not its own child
            out.push_back({ &p, &e });
        }
    }
    return out;
}

ResourceDB& resourceDB() { static ResourceDB db; return db; }

} // namespace slrr
