// The script compiler: SLRR's Java dialect to TUFA class files, as the
// engine's own "DEBUG COMPILE ALL JAVAs" (System.compileAll, 0x00418EB0)
// produces them.
//
// The output is checked against the original compiler byte for byte: the
// install ships 133 sources next to the classes the engine compiled from
// them (--compiletest). Everything about the shape - the order constants are
// interned in, the line each node carries, the markers around calls and
// member chains, the scope-release nodes at the end of a body - follows
// those pairs, not a guess at what an interpreter would accept.
//
// Passes, as the constant order shows the original runs them:
//   1. parse the file; type descriptors are interned as the parser meets
//      them (fields, a method's parameters then its return, local, `new`
//      and cast types, in source order);
//   2. declare: field names in source order, then each method's descriptor
//      and name;
//   3. generate: method bodies in source order, then field initialisers;
//      field and method references are interned as generated;
//   4. the literal pool: string literals, resource ids (their pack path
//      first), and names of calls resolved at run time, in tree order.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace slrr {
namespace jc {

// What the compiler needs to know about a class it does not compile itself:
// its super, and its members' names, descriptors and flags.
struct ClassInfo {
    std::string name, super;
    uint32_t flags = 0;                      // CLSS flags (1: interface)
    std::vector<std::string> ifaces;
    struct Member { std::string name, desc; uint32_t flags = 0; bool isStatic = false; };
    std::vector<Member> fields, methods;
};

// Looks a class up by its full name (java.game.parts.Part); null if none.
using ClassLookup = std::function<const ClassInfo*(const std::string&)>;

struct Output {
    std::string mainClass;                   // the first class in the file
    std::vector<uint8_t> bytes;              // every class in the file, TUFA modules back to back
    std::vector<ClassInfo> declared;         // what the file declares
    std::vector<std::string> warnings;       // reported, compiled anyway (as the engine does)
};

// A resource literal's pack (parts\CMS_Brakes.rpk, as written) to the path
// the engine has it under, or "" when there is no such pack.
using PackLookup = std::function<std::string(const std::string&)>;

// Compile one source file's text. `err` gets "file:line: message" on failure.
bool compileSource(const std::string& text, const std::string& fileName,
                   const ClassLookup& lookup, Output& out, std::string& err,
                   const PackLookup& packs = PackLookup());

} // namespace jc
} // namespace slrr
