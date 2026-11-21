#include "tufa.h"
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace slrr {

static const uint8_t kImm[] = {
    0x01,0x02,0x03,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0D,0x0E,0x11,0x12,
    0x14,0x15,0x16,0x17,0x19,0x1A,0x1B,0x1C,0x25,0x26,0x27
};

bool opHasImm(uint8_t op) {
    for (uint8_t c : kImm) if (c == op) return true;
    return false;
}

const std::string* Module::str(uint32_t i) const {
    if (i >= cons.size()) return nullptr;
    const Const& c = cons[i];
    if (c.k == Const::Str) return &c.s;
    if (c.k == Const::Cls) return str(c.a);
    return nullptr;
}

std::string Module::cname(uint32_t i) const {
    const std::string* s = str(i);
    return s ? *s : std::string();
}

namespace {

struct Reader {
    const uint8_t* p;
    size_t n;
    size_t at = 0;
    uint32_t u32() {
        if (at + 4 > n) throw std::runtime_error("read past end");
        uint32_t v;
        std::memcpy(&v, p + at, 4);
        at += 4;
        return v;
    }
};

struct Chunk { size_t ds = 0, de = 0; bool present = false; };

uint32_t rd32(const uint8_t* p, size_t off) {
    uint32_t v; std::memcpy(&v, p + off, 4); return v;
}
uint16_t rd16(const uint8_t* p, size_t off) {
    uint16_t v; std::memcpy(&v, p + off, 2); return v;
}

void parseCons(const uint8_t* d, size_t ds, size_t de, Module& m) {
    uint32_t count = rd32(d, ds);
    size_t p = ds + 4;
    m.cons.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        if (p + 4 > de) throw std::runtime_error("CONS ran past chunk");
        uint32_t tag = rd32(d, p); p += 4;
        Const c;
        switch (tag) {
        case 0: {                               // UTF-8 string
            uint32_t len = rd32(d, p); p += 4;
            if (p + len + 1 > de) throw std::runtime_error("CONS string overruns");
            c.k = Const::Str;
            c.s.assign(reinterpret_cast<const char*>(d + p), len);
            p += len + 1;                       // trailing NUL
            break;
        }
        case 3: c.k = Const::Rid; c.a = rd32(d,p); c.b = rd32(d,p+4); p += 8; break;
        case 4: c.k = Const::Cls; c.a = rd32(d,p);                    p += 4; break;
        case 5: c.k = Const::Ref; c.a = rd32(d,p); c.b = rd32(d,p+4); p += 8; break;
        case 7: c.k = Const::Nat; c.a = rd32(d,p); c.b = rd32(d,p+4); p += 8; break;
        default: throw std::runtime_error("unknown CONS tag");
        }
        m.cons.push_back(std::move(c));
    }
    if (p != de) throw std::runtime_error("CONS did not consume the chunk exactly");
}

// MTHD and FILD share one shape:
//   u32 nStatic, nStatic records, u32 nInstance, nInstance records
void parseMthd(const uint8_t* d, size_t ds, size_t de, Module& m) {
    size_t p = ds;
    for (int phase = 0; phase < 2; phase++) {
        if (p + 4 > de) throw std::runtime_error("MTHD truncated");
        uint32_t n = rd32(d, p); p += 4;
        if (p + 20ull * n > de) throw std::runtime_error("MTHD records overrun");
        for (uint32_t i = 0; i < n; i++) {
            MethodDecl r;
            r.flags   = rd32(d, p);
            r.name    = rd32(d, p + 4);
            r.desc    = rd32(d, p + 8);
            r.tree    = rd32(d, p + 12);
            r.nlocals = rd32(d, p + 16);
            r.isStatic = (phase == 0);
            p += 20;
            m.methods.push_back(r);
        }
    }
    if (p != de) throw std::runtime_error("MTHD did not consume the chunk exactly");
}

void parseFild(const uint8_t* d, size_t ds, size_t de, Module& m) {
    size_t p = ds;
    for (int phase = 0; phase < 2; phase++) {
        if (p + 4 > de) throw std::runtime_error("FILD truncated");
        uint32_t n = rd32(d, p); p += 4;
        if (p + 16ull * n > de) throw std::runtime_error("FILD records overrun");
        for (uint32_t i = 0; i < n; i++) {
            FieldDecl r;
            r.flags = rd32(d, p);
            r.name  = rd32(d, p + 4);
            r.desc  = rd32(d, p + 8);
            r.init  = rd32(d, p + 12);
            r.isStatic = (phase == 0);
            p += 16;
            m.fields.push_back(r);
        }
    }
    if (p != de) throw std::runtime_error("FILD did not consume the chunk exactly");
}

void parseTree(const uint8_t* d, size_t ds, size_t de, Module& m) {
    uint32_t nt = rd32(d, ds);
    size_t p = ds + 4;
    m.trees.resize(nt);
    for (uint32_t t = 0; t < nt; t++) {
        if (p + 4 > de) throw std::runtime_error("TREE truncated");
        uint32_t cnt = rd32(d, p); p += 4;
        m.trees[t].nodes.resize(cnt);
        for (uint32_t i = 0; i < cnt; i++) {
            if (p + 3 > de) throw std::runtime_error("TREE node truncated");
            Node& nd = m.trees[t].nodes[i];
            nd.op   = d[p];
            nd.slot = rd16(d, p + 1);
            nd.hasImm = opHasImm(nd.op);
            if (nd.hasImm) {
                if (p + 7 > de) throw std::runtime_error("TREE imm truncated");
                nd.imm = rd32(d, p + 3);
                p += 7;
            } else {
                p += 3;
            }
        }
    }
    if (p != de) throw std::runtime_error("TREE did not consume the chunk exactly");
}

} // anonymous namespace

void loadFile(const std::string& path, std::vector<Module>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + path);
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(buf.data(), 1, static_cast<size_t>(sz), f) != (size_t)sz) {
        std::fclose(f);
        throw std::runtime_error("short read on " + path);
    }
    std::fclose(f);
    const uint8_t* d = buf.data();
    size_t n = buf.size();

    size_t p = 0;
    while (p + 12 <= n && std::memcmp(d + p, "TUFA", 4) == 0) {
        Module m;
        m.file = path;
        Chunk cons, fild, mthd, clss, tree;
        size_t q = p + 12;
        while (q + 8 <= n) {
            char tag[5] = {0};
            std::memcpy(tag, d + q, 4);
            uint32_t csz = rd32(d, q + 4);
            size_t ds = q + 8, de = ds + csz;
            if (de > n) throw std::runtime_error("chunk overruns file in " + path);
            Chunk* target = nullptr;
            if      (!std::memcmp(tag, "CONS", 4)) target = &cons;
            else if (!std::memcmp(tag, "FILD", 4)) target = &fild;
            else if (!std::memcmp(tag, "MTHD", 4)) target = &mthd;
            else if (!std::memcmp(tag, "CLSS", 4)) target = &clss;
            else if (!std::memcmp(tag, "TREE", 4)) target = &tree;
            else break;
            target->ds = ds; target->de = de; target->present = true;
            q = de;
            if (!std::memcmp(tag, "TREE", 4)) break;
        }
        if (!cons.present || !clss.present) break;

        parseCons(d, cons.ds, cons.de, m);
        if (mthd.present) parseMthd(d, mthd.ds, mthd.de, m);
        if (fild.present) parseFild(d, fild.ds, fild.de, m);
        if (tree.present) parseTree(d, tree.ds, tree.de, m);

        if (clss.de - clss.ds < 20) throw std::runtime_error("CLSS too short");
        uint32_t thisIdx  = rd32(d, clss.ds + 8);
        uint32_t superIdx = rd32(d, clss.ds + 12);
        uint32_t nIf      = rd32(d, clss.ds + 16);
        m.classFlags = rd32(d, clss.ds + 4);
        m.name  = m.cname(thisIdx);
        m.super = m.cname(superIdx);
        for (uint32_t i = 0; i < nIf; i++) {
            size_t o = clss.ds + 20 + 4ull * i;
            if (o + 4 <= clss.de) m.ifaces.push_back(m.cname(rd32(d, o)));
        }
        if (!m.name.empty()) out.push_back(std::move(m));
        if (q <= p) break;
        p = q;
    }
}

} // namespace slrr
