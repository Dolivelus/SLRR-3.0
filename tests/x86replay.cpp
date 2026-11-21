// Replays one engine call on a memory snapshot of the running original
// (tools/procmem.py snap) and compares the result with the snapshot taken
// after the original made the same call.
//   x86replay BEFORE AFTER FN ESP ECX EBX ESI EDI EBP [watch ADDR LEN]...
#include "../src/x86host.h"
#include <cstdio>
#include <chrono>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cmath>
using namespace slrr;
#include <csignal>
static x86::M* gM = nullptr;
static void onSegv(int) { std::fprintf(stderr, "SEGV in engine block %08x (esp %08x eax %08x ecx %08x esi %08x edi %08x)\n", gM ? gM->pc : 0, gM ? gM->esp : 0, gM ? gM->eax : 0, gM ? gM->ecx : 0, gM ? gM->esi : 0, gM ? gM->edi : 0); if (gM) for (int k = 0; k < 64; ++k) { uint64_t v = gM->ring[(gM->ringi + k) & 63]; std::fprintf(stderr, "  %08x esp %08x\n", (unsigned)v, (unsigned)(v >> 32)); } std::_Exit(11); }
struct Reg { uint32_t lo, hi; };
static std::vector<Reg> load(const std::string& dir, bool into) {
    std::vector<Reg> r;
    std::ifstream idx(dir + "/index.txt");
    std::string a, b, perm;
    while (idx >> a >> b >> perm) {
        uint32_t lo = std::stoul(a, nullptr, 16), hi = std::stoul(b, nullptr, 16);
        r.push_back({lo, hi});
        if (!into) continue;
        x86::space().commitRange(lo, hi - lo);
        std::ifstream f(dir + "/" + a + ".bin", std::ios::binary);
        f.read((char*)x86::space().base + lo, hi - lo);
    }
    return r;
}
int main(int argc, char** argv) {
    if (argc < 10) { std::fprintf(stderr, "usage\n"); return 1; }
    if (!x86::space().init("/home/claude/slrr-work/Slrr_GI.exe")) { std::fprintf(stderr, "%s\n", x86::space().error.c_str()); return 1; }
    auto regs = load(argv[1], true);
    x86::space().heapNext = 0x20000000u; x86::space().commitRange(0x20000000u, 0x4000000u);
    x86::M m; gM = &m; std::signal(SIGSEGV, onSegv); m.mem = x86::space().base; m.fcw = 0x27f; m.fsbase = 0x23f00000u;
    uint32_t fn = std::stoul(argv[3], nullptr, 16);
    m.esp = std::stoul(argv[4], nullptr, 16); m.ecx = std::stoul(argv[5], nullptr, 16);
    m.ebx = std::stoul(argv[6], nullptr, 16); m.esi = std::stoul(argv[7], nullptr, 16);
    m.edi = std::stoul(argv[8], nullptr, 16); m.ebp = std::stoul(argv[9], nullptr, 16);
    x86::Fn f = x86::lookup(fn);
    if (!f) { std::fprintf(stderr, "no fn\n"); return 1; }
    auto t0 = std::chrono::steady_clock::now();
    const uint32_t esp0 = m.esp, ebx0 = m.ebx, esi0 = m.esi, edi0 = m.edi, ebp0 = m.ebp, ecx0 = m.ecx;
    const int reps = std::getenv("REPLAY_REPEAT") ? atoi(std::getenv("REPLAY_REPEAT")) : 1;
    for (int r = 0; r < reps; ++r) {
        m.esp = esp0; m.ebx = ebx0; m.esi = esi0; m.edi = edi0; m.ebp = ebp0; m.ecx = ecx0;
        f(m);
        if (std::getenv("REPLAY_TRACE") && r % 50 == 0) {
            uint32_t b = std::stoul(std::getenv("REPLAY_TRACE"), nullptr, 16);
            uint32_t S = b + 0x64 + (m.r32(b + 0x20c) & 1) * 0xd4;
            std::printf("step %d pos %.3f %.3f %.3f vel %.3f %.3f %.3f\n", r, m.rf(S), m.rf(S + 4), m.rf(S + 8), m.rf(S + 12), m.rf(S + 16), m.rf(S + 20));
        }
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%.2f ms; ", ms);
    std::printf("returned eax=%08x esp=%08x steps\n", m.eax, m.esp);
    // compare with AFTER for watch ranges
    for (int i = 10; i + 2 < argc + 1 && i + 2 <= argc; i += 3) {
        if (std::string(argv[i]) != "watch") break;
        uint32_t a = std::stoul(argv[i + 1], nullptr, 16), n = std::stoul(argv[i + 2], nullptr, 0);
        // find in AFTER
        std::ifstream idx(std::string(argv[2]) + "/index.txt"); std::string s1, s2, pm; std::vector<uint8_t> want;
        while (idx >> s1 >> s2 >> pm) {
            uint32_t lo = std::stoul(s1, nullptr, 16), hi = std::stoul(s2, nullptr, 16);
            if (a >= lo && a + n <= hi) {
                std::ifstream ff(std::string(argv[2]) + "/" + s1 + ".bin", std::ios::binary);
                ff.seekg(a - lo); want.resize(n); ff.read((char*)want.data(), n);
            }
        }
        int bad = 0; double worst = 0;
        for (uint32_t o = 0; o + 4 <= n; o += 4) {
            float x, y; std::memcpy(&x, m.p(a + o), 4); std::memcpy(&y, &want[o], 4);
            uint32_t ux, uy; std::memcpy(&ux, &x, 4); std::memcpy(&uy, &y, 4);
            if (ux == uy) continue;
            double rel = std::fabs((double)x - y) / std::max({std::fabs((double)x), std::fabs((double)y), 1e-30});
            if (rel > worst) worst = rel;
            if (rel > 1e-5 && bad++ < 12) std::printf("  %08x+%03x lifted %08x %g  original %08x %g\n", a, o, ux, x, uy, y);
        }
        std::printf("watch %08x %u: %d differ (worst rel %g)\n", a, n, bad, worst);
    }
    if (const char* dd = std::getenv("REPLAY_DUMP")) {
        // our post-state: every snapshot region plus our own heap
        std::ifstream idx(std::string(argv[1]) + "/index.txt"); std::string s1, s2, pm;
        std::ofstream ix(std::string(dd) + "/index.txt");
        while (idx >> s1 >> s2 >> pm) {
            uint32_t lo = std::stoul(s1, nullptr, 16), hi = std::stoul(s2, nullptr, 16);
            std::vector<uint8_t> want(hi - lo);
            std::ifstream(std::string(argv[2]) + "/" + s1 + ".bin", std::ios::binary).read((char*)want.data(), hi - lo);
            if (std::memcmp(want.data(), m.p(lo), hi - lo) == 0) continue;   // only regions that differ
            std::ofstream(std::string(dd) + "/" + s1 + ".bin", std::ios::binary).write((const char*)m.p(lo), hi - lo);
            ix << s1 << " " << s2 << " " << pm << "\n";
        }
        char nm[16]; std::snprintf(nm, sizeof nm, "%08x", 0x20000000u);
        const uint32_t hn = x86::space().heapNext;
        std::ofstream(std::string(dd) + "/" + nm + ".bin", std::ios::binary).write((const char*)m.p(0x20000000u), hn - 0x20000000u);
        ix << nm << " " << std::hex << hn << " heap\n";
    }
    if (std::getenv("REPLAY_FULLDIFF")) {
        std::ifstream idx(std::string(argv[2]) + "/index.txt"); std::string s1, s2, pm;
        long total = 0, bad = 0, badbig = 0;
        while (idx >> s1 >> s2 >> pm) {
            uint32_t lo = std::stoul(s1, nullptr, 16), hi = std::stoul(s2, nullptr, 16);
            std::vector<uint8_t> want(hi - lo);
            std::ifstream ff(std::string(argv[2]) + "/" + s1 + ".bin", std::ios::binary);
            ff.read((char*)want.data(), hi - lo);
            long rb = 0, rbig = 0;
            for (uint32_t o = 0; o + 4 <= hi - lo; o += 4) {
                uint32_t x, y; std::memcpy(&x, m.p(lo + o), 4); std::memcpy(&y, &want[o], 4);
                total++;
                if (x == y) continue;
                rb++;
                float fx, fy; std::memcpy(&fx, &x, 4); std::memcpy(&fy, &y, 4);
                double rel = std::fabs((double)fx - fy) / std::max({std::fabs((double)fx), std::fabs((double)fy), 1e-30});
                if (!(rel < 1e-4)) { rbig++; if (rbig <= (std::getenv("REPLAY_BIGMAX") ? atoi(std::getenv("REPLAY_BIGMAX")) : 3) && !(x >= 0x20000000u && x < 0x21000000u)) std::printf("    big %08x: lifted %08x original %08x\n", lo + o, x, y); }
            }
            if (rb) std::printf("region %08x-%08x %s: %ld differ, %ld big\n", lo, hi, pm.c_str(), rb, rbig);
            bad += rb; badbig += rbig;
        }
        std::printf("full diff: %ld of %ld dwords differ, %ld beyond 1e-4\n", bad, total, badbig);
    }
    return 0;
}
