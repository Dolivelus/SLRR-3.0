// Runs translated engine functions on a scripted memory state, for checking
// against the original under unicorn (tools/x86oracle.py speaks the same
// script). Lines: "w ADDR HEX", "f ADDR FLOAT...", "call FN THIS ARG...",
// "r ADDR LEN", "fpu" (print and clear the x87 stack top).
#include "../src/x86host.h"
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <cstring>
using namespace slrr;
int main(int argc, char** argv) {
    const char* exe = argc > 1 ? argv[1] : "/home/claude/slrr-work/Slrr_GI.exe";
    if (!x86::space().init(exe)) { std::fprintf(stderr, "%s\n", x86::space().error.c_str()); return 1; }
    x86::M m; x86::initMachine(m, 0x0fe00000u);
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string op; ss >> op;
        if (op == "w") {
            std::string a, h; ss >> a >> h; uint32_t ad = std::stoul(a, nullptr, 16);
            for (size_t i = 0; i + 1 < h.size(); i += 2) m.w8(ad + i / 2, std::stoul(h.substr(i, 2), nullptr, 16));
        } else if (op == "f") {
            std::string a; ss >> a; uint32_t ad = std::stoul(a, nullptr, 16); float v;
            while (ss >> v) { std::memcpy(m.p(ad), &v, 4); ad += 4; }
        } else if (op == "call") {
            std::string fn, th; ss >> fn >> th; std::vector<uint32_t> args; std::string x;
            while (ss >> x) args.push_back(std::stoul(x, nullptr, 16));
            uint32_t f = std::stoul(fn, nullptr, 16), t = std::stoul(th, nullptr, 16);
            for (size_t i = args.size(); i-- > 0;) m.push(args[i]);
            m.ecx = t; m.esp -= 4; m.w32(m.esp, 0);
            x86::Fn F = x86::lookup(f); if (!F) { std::printf("nofn\n"); return 1; }
            F(m);
            std::printf("eax %08x\n", m.eax);
        } else if (op == "r") {
            std::string a; uint32_t n; ss >> a >> n; uint32_t ad = std::stoul(a, nullptr, 16);
            std::printf("r %08x ", ad);
            for (uint32_t i = 0; i < n; ++i) std::printf("%02x", m.r8(ad + i));
            std::printf("\n");
        } else if (op == "fpu") {
            std::printf("fpu %.17g\n", m.ST(0)); m.fpop();
        }
    }
    return 0;
}
