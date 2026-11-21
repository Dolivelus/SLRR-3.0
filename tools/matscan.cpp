// Walks every mesh file under an install and prints one TAB-separated row
// per material. This is the instrument the flag work needs: the material
// bits cannot be read off a single car, only off the whole corpus, and the
// same scan over a SECOND Invictus game is what disproves a correlation
// that holds only in SLRR.
//
//   g++ -O2 -std=c++17 -I src -o matscan tools/matscan.cpp \
//       src/scx.cpp src/rpk.cpp src/texture.cpp src/progress.cpp -lz
//   ./matscan /path/to/install > mats.tsv
#include "scx.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>
using namespace slrr;

static void walk(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
        std::string p = dir + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st)) continue;
        if (S_ISDIR(st.st_mode)) { walk(p, out); continue; }
        const char* dot = std::strrchr(e->d_name, '.');
        if (!dot) continue;
        std::string ext = dot;
        for (char& c : ext) c = (char)tolower((unsigned char)c);
        if (ext == ".scx" || ext == ".scy" || ext == ".sco") out.push_back(p);
    }
    closedir(d);
}

static const char* slot(const ScxTexMap& t, char* buf) {
    if (!t.present) { std::strcpy(buf, "-\t-"); return buf; }
    std::sprintf(buf, "%u\t%u", t.index, t.channel);
    return buf;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("matscan <install root>\n"); return 1; }
    std::vector<std::string> files;
    walk(argv[1], files);
    const size_t rootLen = std::strlen(argv[1]);
    std::printf("file\tmesh\tmaterial\tver\tflags\ttypeword"
                "\tdiff\tdiffch\tmix2\tmix2ch\tbump\tbumpch\trefl\treflch"
                "\temis\temisch\tslot5\tslot5ch\treflint\tspecint\talpha\tuvsets\tverts\n");
    size_t ok = 0, bad = 0;
    for (const std::string& f : files) {
        ScxFile s; std::string e;
        if (!loadScx(f, s, &e)) { bad++; continue; }
        ok++;
        for (size_t mi = 0; mi < s.meshes.size(); mi++) {
            const ScxMesh& m = s.meshes[mi];
            int uvsets = 0;
            for (const ScxVertex& v : m.verts)
                for (int c = 0; c < 3; c++)
                    if (v.uv[c][0] != 0.f || v.uv[c][1] != 0.f) uvsets |= 1 << c;
            std::string nm = m.material.name;
            for (char& c : nm) if (c == '\t') c = ' ';
            char a[32], b[32], c2[32], d2[32], e2[32], f2[32];
            std::printf("%s\t%zu\t%s\t%u\t0x%X\t0x%X"
                        "\t%s\t%s\t%s\t%s\t%s\t%s\t%.3f\t%.3f\t%.3f\t%d\t%zu\n",
                        f.c_str() + rootLen, mi, nm.c_str(),
                        s.version, m.material.flags, m.material.typeWord,
                        slot(m.material.diffuseMap, a),
                        slot(m.material.diffuseMix2, b),
                        slot(m.material.bumpMap, c2),
                        slot(m.material.reflectionMap, d2),
                        slot(m.material.emissiveMap, e2),
                        slot(m.material.slot5, f2),
                        m.material.reflectIntensity, m.material.specIntensity,
                        m.material.diffuse[3], uvsets, m.verts.size());
        }
    }
    std::fprintf(stderr, "%zu files parsed, %zu failed\n", ok, bad);
    return 0;
}
