// The compiler's host side: classes it compiles against come from the VM,
// System.compileAll walks a folder, and --compiletest checks the compiler
// against the classes the engine compiled from the shipped sources.
#include "compiler.h"
#include "vm.h"
#include "compat_dirent.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <sys/stat.h>
#include <strings.h>

namespace slrr {

namespace {

std::string readFile(const std::string& p, bool& ok) {
    std::ifstream f(p, std::ios::binary);
    ok = (bool)f;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<uint8_t> readBytes(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Every .java under dir.
void findJava(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        const std::string p = dir + "/" + n;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) findJava(p, out);
        else if (n.size() > 5 && n.compare(n.size() - 5, 5, ".java") == 0) out.push_back(p);
    }
    closedir(d);
}

std::string parentDir(const std::string& p) {
    const size_t s = p.find_last_of('/');
    return s == std::string::npos ? std::string(".") : p.substr(0, s);
}
std::string baseName(const std::string& p) {
    const size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

} // namespace

// A pack path as written in a resource literal, found on disk under the
// game root (case-insensitively, as the engine's Windows file system does),
// and given back with the case it has there.
jc::PackLookup diskPackLookup(const std::string& root) {
    auto cache = std::make_shared<std::map<std::string, std::string>>();
    return [cache, root](const std::string& rel) -> std::string {
        auto it = cache->find(rel);
        if (it != cache->end()) return it->second;
        std::string cur = root, out;
        size_t b = 0;
        bool ok = true;
        while (ok && b <= rel.size()) {
            size_t e = rel.find('\\', b);
            if (e == std::string::npos) e = rel.size();
            const std::string part = rel.substr(b, e - b);
            DIR* d = opendir(cur.c_str());
            ok = false;
            if (d) {
                while (dirent* de = readdir(d)) {
                    if (strcasecmp(de->d_name, part.c_str()) == 0) {
                        cur += std::string("/") + de->d_name;
                        out += (out.empty() ? "" : "\\") + std::string(de->d_name);
                        ok = true;
                        break;
                    }
                }
                closedir(d);
            }
            b = e + 1;
        }
        const std::string r = ok ? out : std::string();
        (*cache)[rel] = r;
        return r;
    };
}

// What the VM knows about a class, in the compiler's terms.
jc::ClassLookup vmClassLookup(VM& vm) {
    auto cache = std::make_shared<std::map<std::string, std::unique_ptr<jc::ClassInfo>>>();
    return [&vm, cache](const std::string& name) -> const jc::ClassInfo* {
        auto it = cache->find(name);
        if (it != cache->end()) return it->second.get();
        Class* c = vm.find(name);
        std::unique_ptr<jc::ClassInfo> ci;
        if (c) {
            ci.reset(new jc::ClassInfo);
            const Module& m = c->mod;
            ci->name = c->name;
            ci->super = m.super;
            ci->flags = m.classFlags;
            ci->ifaces = m.ifaces;
            for (const FieldDecl& f : m.fields)
                ci->fields.push_back({m.cname(f.name), m.cname(f.desc), f.flags, f.isStatic});
            for (const MethodDecl& md : m.methods)
                ci->methods.push_back({m.cname(md.name), m.cname(md.desc), md.flags, md.isStatic});
        }
        const jc::ClassInfo* r = ci.get();
        (*cache)[name] = std::move(ci);
        return r;
    };
}

// Compile one file to <parent of its folder>/<Class>.class, as the engine
// does (sources sit in a src/ folder beside the classes). Returns false and
// fills err on a compile error.
bool compileJavaFile(VM& vm, const std::string& javaPath, std::string* outPath, std::string& err) {
    bool ok = false;
    const std::string text = readFile(javaPath, ok);
    if (!ok) { err = "cannot read " + javaPath; return false; }
    jc::Output o;
    if (!jc::compileSource(text, javaPath, vmClassLookup(vm), o, err, diskPackLookup(scriptPath(".", false)))) return false;
    for (const std::string& w : o.warnings) std::printf("!%s\n", w.c_str());
    std::string simple = o.mainClass.substr(o.mainClass.rfind('.') + 1);
    const std::string dest = parentDir(parentDir(javaPath)) + "/" + simple + ".class";
    if (readBytes(dest) != o.bytes) {
        std::ofstream f(dest, std::ios::binary);
        if (!f) { err = "cannot write " + dest; return false; }
        f.write((const char*)o.bytes.data(), (std::streamsize)o.bytes.size());
    }
    if (outPath) *outPath = dest;
    return true;
}

// System.compileAll(dir): every .java under dir. Errors are printed the way
// the engine's console shows them and do not stop the run. Returns the
// number of files that failed.
int compileAllUnder(VM& vm, const std::string& dir) {
    std::vector<std::string> files;
    findJava(dir, files);
    int bad = 0, good = 0;
    for (const std::string& f : files) {
        std::string err, out;
        if (compileJavaFile(vm, f, &out, err)) good++;
        else { bad++; std::printf("!%s\n", err.c_str()); }
    }
    std::printf("[compile] %d compiled, %d failed under %s\n", good, bad, dir.c_str());
    return bad;
}

// --compiletest [filter]: compile each shipped source and compare with the
// class the engine compiled from it, byte for byte.
int compileTestDemo(VM& vm, const std::string& root, const char* filter, bool verbose) {
    std::vector<std::string> files;
    findJava(root, files);
    std::sort(files.begin(), files.end());
    int same = 0, differ = 0, failed = 0, noClass = 0;
    auto lookup = vmClassLookup(vm);
    auto packs = diskPackLookup(root);
    for (const std::string& f : files) {
        if (filter && f.find(filter) == std::string::npos) continue;
        bool ok = false;
        const std::string text = readFile(f, ok);
        jc::Output o;
        std::string err;
        if (!jc::compileSource(text, f, lookup, o, err, packs)) {
            failed++;
            std::printf("FAIL  %s\n", err.c_str());
            continue;
        }
        const std::string simple = o.mainClass.substr(o.mainClass.rfind('.') + 1);
        const std::string ref = parentDir(parentDir(f)) + "/" + simple + ".class";
        const std::vector<uint8_t> want = readBytes(ref);
        if (want.empty()) { noClass++; if (verbose) std::printf("NOCLS %s\n", f.c_str()); continue; }
        if (want == o.bytes) { same++; if (verbose) std::printf("SAME  %s\n", f.c_str()); continue; }
        differ++;
        size_t at = 0;
        while (at < want.size() && at < o.bytes.size() && want[at] == o.bytes[at]) at++;
        std::printf("DIFF  %s  (%zu vs %zu bytes, first difference at %zu)\n", f.c_str(), o.bytes.size(), want.size(), at);
        if (verbose) {
            const std::string mine = "/tmp/claude-0/jc_mine.class";
            std::ofstream(mine, std::ios::binary).write((const char*)o.bytes.data(), (std::streamsize)o.bytes.size());
            std::printf("      wrote %s\n", mine.c_str());
        }
    }
    std::printf("\ncompiled %d sources: %d byte-identical, %d differ, %d failed, %d with no class to compare\n",
                same + differ + failed + noClass, same, differ, failed, noClass);
    return differ + failed == 0 ? 0 : 1;
}

} // namespace slrr
