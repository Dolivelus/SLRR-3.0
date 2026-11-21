// SLRR TUFA container reader.
#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace slrr {

static const uint32_t NOTREE = 0xFFFFFFFFu;

struct Const {
    enum K { Str, Rid, Cls, Ref, Nat } k = Str;
    std::string s;          // Str
    uint32_t a = 0, b = 0;  // Rid/Ref/Nat pair; Cls uses a
};

struct Node {
    uint8_t  op   = 0;
    uint16_t slot = 0;
    uint32_t imm  = 0;
    bool     hasImm = false;
};

struct Tree { std::vector<Node> nodes; };

struct MethodDecl {
    uint32_t flags = 0, name = 0, desc = 0, tree = NOTREE, nlocals = 0;
    bool isStatic = false;
    bool isNative() const { return (flags & 0x40) != 0; }
};

struct FieldDecl {
    uint32_t flags = 0, name = 0, desc = 0, init = NOTREE;
    bool isStatic = false;
};

struct Module {
    std::string name, super;
    std::vector<std::string> ifaces;
    uint32_t classFlags = 0;
    std::vector<Const>      cons;
    std::vector<Tree>       trees;
    std::vector<MethodDecl> methods;
    std::vector<FieldDecl>  fields;
    std::string file;

    // CONS helpers
    const std::string* str(uint32_t i) const;
    std::string        cname(uint32_t i) const;   // Str or Cls -> name
    // cname() builds a string every call, and a resolved field reference
    // needs one per field ACCESS - the hottest path in the interpreter. The
    // pieces a field reference needs are fixed per CONS index, so they are
    // worked out once and kept here.
    struct FieldRef {
        const std::string* name = nullptr;   // interned in `cons`
        std::string cls;                     // the declaring class
        char ty = 0;                         // first char of its descriptor
        bool ready = false;
    };
    mutable std::unordered_map<uint32_t, FieldRef> fieldRefs;
};

bool opHasImm(uint8_t op);

// Parse every TUFA module in a file. Appends to `out`. Throws on malformed input.
void loadFile(const std::string& path, std::vector<Module>& out);

} // namespace slrr
