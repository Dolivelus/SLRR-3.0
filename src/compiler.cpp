// The script compiler. See compiler.h.
#include "compiler.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace slrr {
namespace jc {
namespace {

// ------------------------------------------------------------------ errors

struct CompileError : std::runtime_error {
    int line;
    CompileError(int l, const std::string& m) : std::runtime_error(m), line(l) {}
};

// ------------------------------------------------------------------- lexer

enum TK { T_EOF, T_ID, T_INT, T_FLOAT, T_STR, T_CHAR, T_RID, T_OP };

struct Tok {
    TK k = T_EOF;
    std::string s;          // identifier, operator, string contents
    int64_t iv = 0;
    double fv = 0;
    int line = 0;
};

// A decimal literal the way the engine's compiler reads it, which is not
// correctly rounded: the integer part accumulates in a 32-bit integer (so
// 50000000000.0 wraps to 2755359744), then each fraction digit adds
// d * 10^-k in single precision, the power kept by dividing by 10 at every
// digit. 0.05 comes out 0x3D4CCCCC, not 0x3D4CCCCD; 1.28 comes out
// 0x3FA3D70B. Matches all 218 distinct literals across the 133 shipped
// source/class pairs.
double engineFloat(const std::string& num) {
    uint32_t ip = 0;
    size_t i = 0;
    for (; i < num.size() && std::isdigit((unsigned char)num[i]); i++) ip = ip * 10u + (uint32_t)(num[i] - '0');
    float v = (float)ip, m = 1.f;
    if (i < num.size() && num[i] == '.') {
        for (i++; i < num.size() && std::isdigit((unsigned char)num[i]); i++) {
            m = m / 10.f;
            v = v + (float)(num[i] - '0') * m;
        }
    }
    if (i < num.size() && (num[i] == 'e' || num[i] == 'E')) {
        // Not in the corpus; read as a power of ten applied in single precision.
        const int ex = std::atoi(num.c_str() + i + 1);
        for (int k = 0; k < ex; k++) v *= 10.f;
        for (int k = 0; k > ex; k--) v /= 10.f;
    }
    return (double)v;
}

// Tokens are scanned only when the parser looks at them, so the "current
// line" - the line of the last token scanned - is where the original
// compiler's lexer stood when it emitted a node. A statement that ends in a
// block leaves it on the `}`; one that had to look for an `else` leaves it
// on whatever follows.
class Lexer {
public:
    Lexer(const std::string& t) : src(t) {}
    const Tok& peek(size_t k = 0) {
        while (buf.size() <= k) buf.push_back(scan());
        return buf[k];
    }
    Tok next() { peek(); Tok t = buf.front(); buf.pop_front(); return t; }
    int line() const { return curLine; }
    bool isOp(const char* op, size_t k = 0) { const Tok& t = peek(k); return t.k == T_OP && t.s == op; }
    bool isId(const char* id, size_t k = 0) { const Tok& t = peek(k); return t.k == T_ID && t.s == id; }

private:
    const std::string& src;
    size_t pos = 0;
    int ln = 1;
    int curLine = 1;
    std::deque<Tok> buf;

    Tok scan() {
        for (;;) {
            while (pos < src.size() && std::isspace((unsigned char)src[pos])) { if (src[pos] == '\n') ln++; pos++; }
            if (pos + 1 < src.size() && src[pos] == '/' && src[pos+1] == '/') {
                while (pos < src.size() && src[pos] != '\n') pos++;
                continue;
            }
            if (pos + 1 < src.size() && src[pos] == '/' && src[pos+1] == '*') {
                pos += 2;
                while (pos + 1 < src.size() && !(src[pos] == '*' && src[pos+1] == '/')) { if (src[pos] == '\n') ln++; pos++; }
                pos = std::min(src.size(), pos + 2);
                continue;
            }
            break;
        }
        Tok t;
        t.line = ln;
        curLine = ln;
        if (pos >= src.size()) { t.k = T_EOF; return t; }
        const char c = src[pos];
        if (std::isalpha((unsigned char)c) || c == '_' || c == '$') {
            size_t b = pos;
            while (pos < src.size() && (std::isalnum((unsigned char)src[pos]) || src[pos] == '_' || src[pos] == '$')) pos++;
            t.k = T_ID; t.s = src.substr(b, pos - b);
            return t;
        }
        if (std::isdigit((unsigned char)c) || (c == '.' && pos + 1 < src.size() && std::isdigit((unsigned char)src[pos+1]))) {
            size_t b = pos;
            if (c == '0' && pos + 1 < src.size() && (src[pos+1] == 'x' || src[pos+1] == 'X')) {
                pos += 2;
                while (pos < src.size() && std::isxdigit((unsigned char)src[pos])) pos++;
                t.iv = (int64_t)std::strtoull(src.substr(b + 2, pos - b - 2).c_str(), nullptr, 16);
                t.k = T_INT;
                if (pos < src.size() && (src[pos] == 'r' || src[pos] == 'R')) { pos++; t.k = T_RID; }
                else if (pos < src.size() && (src[pos] == 'l' || src[pos] == 'L')) pos++;
                t.s = src.substr(b, pos - b);
                return t;
            }
            bool fl = false;
            while (pos < src.size() && std::isdigit((unsigned char)src[pos])) pos++;
            if (pos < src.size() && src[pos] == '.' && !(pos + 1 < src.size() && std::isalpha((unsigned char)src[pos+1]) && src[pos+1] != 'e' && src[pos+1] != 'E' && src[pos+1] != 'f' && src[pos+1] != 'F')) {
                fl = true; pos++;
                while (pos < src.size() && std::isdigit((unsigned char)src[pos])) pos++;
            }
            if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
                size_t q = pos + 1;
                if (q < src.size() && (src[q] == '+' || src[q] == '-')) q++;
                if (q < src.size() && std::isdigit((unsigned char)src[q])) {
                    fl = true; pos = q;
                    while (pos < src.size() && std::isdigit((unsigned char)src[pos])) pos++;
                }
            }
            std::string num = src.substr(b, pos - b);
            if (pos < src.size() && (src[pos] == 'f' || src[pos] == 'F' || src[pos] == 'd' || src[pos] == 'D')) { fl = true; pos++; }
            else if (pos < src.size() && (src[pos] == 'l' || src[pos] == 'L')) pos++;
            t.s = num;
            if (fl) { t.k = T_FLOAT; t.fv = engineFloat(num); }
            else { t.k = T_INT; t.iv = (int64_t)std::strtoull(num.c_str(), nullptr, 10); }
            return t;
        }
        if (c == '"' || c == '\'') {
            const char q = c;
            pos++;
            std::string v;
            while (pos < src.size() && src[pos] != q) {
                char ch = src[pos++];
                if (ch == '\n') ln++;
                if (ch == '\\' && pos < src.size()) {
                    char e = src[pos++];
                    switch (e) {
                    case 'n': ch = '\n'; break;
                    case 't': ch = '\t'; break;
                    case 'r': ch = '\r'; break;
                    case 'b': ch = '\b'; break;
                    case 'f': ch = '\f'; break;
                    case '0': ch = '\0'; break;
                    default: ch = e; break;
                    }
                }
                v.push_back(ch);
            }
            pos++;
            t.k = q == '"' ? T_STR : T_CHAR;
            t.s = v;
            if (t.k == T_CHAR) t.iv = v.empty() ? 0 : (unsigned char)v[0];
            return t;
        }
        static const char* ops[] = {">>>=", "<<=", ">>=", ">>>", "==", "!=", "<=", ">=", "&&", "||", "++", "--",
                                    "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", nullptr};
        for (const char** o = ops; *o; o++) {
            const size_t n = std::strlen(*o);
            if (src.compare(pos, n, *o) == 0) { t.k = T_OP; t.s = *o; pos += n; return t; }
        }
        t.k = T_OP; t.s = std::string(1, c); pos++;
        return t;
    }
};

// --------------------------------------------------------------------- AST

struct Expr;
struct Stmt;
using EP = std::unique_ptr<Expr>;
using SP = std::unique_ptr<Stmt>;

enum class EK {
    Int, Float, Str, Bool, Null, Rid,          // literals
    Name,                                       // a bare identifier
    Field,                                      // a.b
    Call,                                       // [a.]m(args)
    SuperCall,                                  // super.m(args)
    New, NewArray, Index, Unary, Binary, Assign, IncDec, Cond, Cast, InstanceOf, This, Paren
};

struct Expr {
    EK k;
    int line = 0;            // where the lexer stood when this node was finished
    int sline = 0;           // where it stood when the node began
    int nline = 0;           // Call/SuperCall: where it stood at the method's name
    std::string name;        // Name/Field/Call/SuperCall: the identifier; Str: text; Rid: pack path
    std::string tdesc;       // New/NewArray/Cast/InstanceOf: the type
    int64_t iv = 0;          // Int, Bool, Rid id
    double fv = 0;
    std::string text;        // literal source text
    int op = 0;              // Unary/Binary operator selector, Assign selector, IncDec selector
    bool hasRecv = false;    // Field/Call: a receiver expression in kids[0]
    std::vector<EP> kids;    // receiver first, then arguments / operands
    std::vector<EP> args;
    int dims = 0;
};

enum class SK { Block, Local, Expr, If, While, Do, For, Switch, Return, Break, Continue, Empty, CtorCall };

struct Declarator { std::string name; std::string desc; EP init; int line = 0; int sline = 0; };

struct SwitchCase { bool isDefault = false; EP label; int line = 0; std::vector<SP> body; };

struct Stmt {
    SK k;
    int line = 0, sline = 0, endLine = 0;
    // The line the lexer is on when the statement that holds this one
    // directly in a block is finished. An if's and a loop's jumps carry it:
    // `if (x) for (...) {...}` gives the for's jumps the line the if reached
    // looking for an `else`.
    int outerEnd = 0;
    std::vector<SP> body;                 // Block / For init
    std::vector<Declarator> decls;        // Local
    EP e;                                 // Expr / If cond / While cond / Return value / For cond / Switch subject
    SP a, b;                              // If then/else, loop body
    std::vector<EP> update;               // For update expressions
    std::vector<SwitchCase> cases;
    bool isSuper = false;                 // CtorCall
    std::vector<EP> args;                 // CtorCall arguments
    int elseLine = 0;
};

struct FieldDecl {
    std::string name, desc;
    uint32_t flags = 0;
    EP init;
    int line = 0;
    int order = 0;
};

struct Param { std::string name, desc; };

struct MethodDecl {
    std::string name, desc, ret;
    uint32_t flags = 0;
    std::vector<Param> params;
    std::unique_ptr<Stmt> body;           // null for native/abstract
    bool isCtor = false;
    int line = 0, endLine = 0;
    int order = 0;
};

struct ClassDecl {
    std::string name, super;
    std::vector<std::string> ifaces;
    uint32_t flags = 0;
    bool isInterface = false;
    std::vector<FieldDecl> fields;
    std::vector<MethodDecl> methods;
    int memberCount = 0;
};

// ------------------------------------------------------------- constants

struct ConsPool {
    struct C { uint32_t tag; std::string s; uint32_t a = 0, b = 0; };
    std::vector<C> v;
    std::map<std::string, uint32_t> strs;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> pairs;
    uint32_t str(const std::string& s) {
        auto it = strs.find(s);
        if (it != strs.end()) return it->second;
        v.push_back({0, s});
        return strs[s] = (uint32_t)v.size() - 1;
    }
    uint32_t pair(uint32_t tag, uint32_t a, uint32_t b) {
        auto key = std::make_tuple(tag, a, b);
        auto it = pairs.find(key);
        if (it != pairs.end()) return it->second;
        C c; c.tag = tag; c.a = a; c.b = b;
        v.push_back(c);
        return pairs[key] = (uint32_t)v.size() - 1;
    }
    uint32_t cls(const std::string& name) { return pair(4, str(name), 0); }
    uint32_t nat(const std::string& n, const std::string& d) { const uint32_t a = str(n); const uint32_t b = str(d); return pair(7, a, b); }
    uint32_t ref(const std::string& c, const std::string& n, const std::string& d) {
        const uint32_t a = cls(c); const uint32_t b = nat(n, d); return pair(5, a, b);
    }
    uint32_t rid(const std::string& path, uint32_t id) { const uint32_t a = str(path); return pair(3, a, id); }
};

// ----------------------------------------------------------------- parser

const std::set<std::string> kPrim = {"int", "float", "void", "boolean", "char", "byte", "short", "long", "double"};

std::string primDesc(const std::string& s) {
    if (s == "int") return "I";
    if (s == "float") return "F";
    if (s == "void") return "V";
    if (s == "boolean") return "Z";
    if (s == "char") return "C";
    if (s == "byte") return "B";
    if (s == "short") return "S";
    if (s == "long") return "J";
    if (s == "double") return "D";
    return "";
}

class Parser {
public:
    Parser(Lexer& l, ConsPool& c, const ClassLookup& lk, const std::string& file)
        : L(l), cons(c), lookup(lk), fileName(file) {}

    std::string package;
    std::vector<std::string> imports;      // "java.io.*" or "java.io.File"
    std::vector<ClassDecl> classes;
    std::set<std::string> localClassNames; // simple names declared in this file

    void parseFile() {
        prescan();
        if (L.isId("package")) {
            L.next();
            package = qualifiedName();
            expect(";");
        }
        while (L.isId("import")) {
            L.next();
            std::string q = L.next().s;
            while (L.isOp(".")) {
                L.next();
                if (L.isOp("*")) { L.next(); q += ".*"; break; }
                q += "." + L.next().s;
            }
            expect(";");
            imports.push_back(q);
        }
        while (L.peek().k != T_EOF) {
            if (L.isOp(";")) { L.next(); continue; }
            classDecl();
        }
    }

    // Resolve a simple or dotted class name to its full name; "" if none.
    std::string resolveClass(const std::string& n) {
        if (n.find('.') != std::string::npos) {
            if (exists(n)) return n;
            return "";
        }
        auto cached = resolved.find(n);
        if (cached != resolved.end()) return cached->second;
        std::string r;
        if (localClassNames.count(n)) r = package.empty() ? n : package + "." + n;
        if (r.empty()) {
            for (const std::string& im : imports)
                if (im.size() > 2 && im.compare(im.size() - 2, 2, ".*") != 0) {
                    const size_t d = im.rfind('.');
                    if (im.substr(d + 1) == n) { r = im; break; }
                }
        }
        if (r.empty() && !package.empty() && exists(package + "." + n)) r = package + "." + n;
        if (r.empty())
            for (const std::string& im : imports)
                if (im.size() > 2 && im.compare(im.size() - 2, 2, ".*") == 0) {
                    const std::string c = im.substr(0, im.size() - 1) + n;
                    if (exists(c)) { r = c; break; }
                }
        if (r.empty() && exists("java.lang." + n)) r = "java.lang." + n;
        resolved[n] = r;
        return r;
    }
    bool exists(const std::string& fq) {
        if (lookup(fq)) return true;
        for (const ClassDecl& c : classes) if (c.name == fq) return true;
        const size_t d = fq.rfind('.');
        const std::string simple = d == std::string::npos ? fq : fq.substr(d + 1);
        const std::string pkg = d == std::string::npos ? "" : fq.substr(0, d);
        return localClassNames.count(simple) && pkg == package;
    }

private:
    Lexer& L;
    ConsPool& cons;
    const ClassLookup& lookup;
    std::string fileName;
    std::map<std::string, std::string> resolved;

    [[noreturn]] void fail(const std::string& m) { throw CompileError(L.line(), m); }
    void expect(const char* op) {
        const Tok t = L.next();
        if (t.k != T_OP || t.s != op) throw CompileError(t.line, std::string("expected '") + op + "', found '" + t.s + "'");
    }
    std::string ident() {
        const Tok t = L.next();
        if (t.k != T_ID) throw CompileError(t.line, "expected an identifier, found '" + t.s + "'");
        return t.s;
    }
    std::string qualifiedName() {
        std::string q = ident();
        while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); q += "." + L.next().s; }
        return q;
    }

    // The class names this file declares, so a type can name one before its
    // declaration is parsed. Done on a separate lexer: it must not move the
    // real one's line.
    void prescan() {
        // Cheap textual scan: `class X` / `interface X`.
        // (A comment containing the word is harmless: it only adds a name.)
        // Handled by the caller passing the text; see compileSource.
    }

public:
    std::vector<std::string> prescanNames;
    // Descriptors as the parser met them, per class (the class being parsed
    // is classes.size()-1 while its body is read; index classes.size() is
    // used before it is pushed). The first class's go straight into the
    // table; a later class's table replays its own.
    std::map<size_t, std::vector<std::string>> classTypes;

    // Type descriptor for a type in the source. Interning happens here: the
    // original compiler puts every descriptor it parses into the constant
    // table on first sight, which is why types come first in CONS.
    std::string typeDesc(const std::string& base, int dims, bool intern = true) {
        std::string d = primDesc(base);
        if (d.empty()) {
            std::string fq = resolveClass(base);
            if (fq.empty()) fq = base;           // unknown: keep the name
            d = "L" + fq + ";";
        }
        for (int i = 0; i < dims; i++) d = "[" + d;
        if (intern) {
            if (classes.size() <= 1) cons.str(d);
            classTypes[classes.size()].push_back(d);
        }
        return d;
    }
    bool looksLikeType(size_t k = 0) {
        const Tok& t = L.peek(k);
        if (t.k != T_ID) return false;
        if (kPrim.count(t.s)) return true;
        return true;
    }
    // Parse a type: name(.name)* ([])*
    std::string parseType(bool intern = true) {
        std::string base = ident();
        while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); base += "." + L.next().s; }
        int dims = 0;
        while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
        return typeDesc(base, dims, intern);
    }

    uint32_t modifiers() {
        uint32_t f = 0;
        for (;;) {
            const Tok& t = L.peek();
            if (t.k != T_ID) break;
            if      (t.s == "public")       f |= 0x01;
            else if (t.s == "private")      f |= 0x04;      // (the engine's numbering:
            else if (t.s == "protected")    f |= 0x02;      //  not the JVM's)
            else if (t.s == "static")       f |= 0x08;
            else if (t.s == "final")        f |= 0x20;
            else if (t.s == "native")       f |= 0x40;
            else if (t.s == "abstract")     f |= 0x80;
            else if (t.s == "synchronized") f |= 0x10;
            else if (t.s == "transient" || t.s == "volatile") {}
            else break;
            L.next();
        }
        return f;
    }

    void classDecl() {
        ClassDecl c;
        c.flags = modifiers();
        if (L.isId("interface")) { L.next(); c.isInterface = true; }
        else if (L.isId("class")) L.next();
        else fail("expected a class declaration, found '" + L.peek().s + "'");
        const std::string simple = ident();
        c.name = package.empty() ? simple : package + "." + simple;
        if (L.isId("extends")) {
            L.next();
            const std::string s = qualifiedName();
            c.super = resolveClass(s);
            if (c.super.empty()) c.super = s;
            while (L.isOp(",")) { L.next(); const std::string s2 = qualifiedName(); std::string r = resolveClass(s2); c.ifaces.push_back(r.empty() ? s2 : r); }
        } else {
            c.super = c.isInterface ? "" : "java.lang.Object";
        }
        if (L.isId("implements")) {
            L.next();
            do {
                const std::string s = qualifiedName();
                const std::string r = resolveClass(s);
                c.ifaces.push_back(r.empty() ? s : r);
            } while (L.isOp(",") && (L.next(), true));
        }
        classes.push_back(std::move(c));
        ClassDecl& cd = classes.back();
        // The constant table opens with this class and its super.
        if (classes.size() == 1) {
            cons.cls(cd.name);
            if (!cd.super.empty()) cons.cls(cd.super);
            for (const std::string& i : cd.ifaces) cons.cls(i);
        }
        expect("{");
        while (!L.isOp("}")) {
            if (L.peek().k == T_EOF) fail("unexpected end of file in class body");
            if (L.isOp(";")) { L.next(); continue; }
            member(cd);
        }
        L.next();
        // The type list ends with the interfaces the class implements (a
        // later class's table also with the class itself).
        for (const std::string& i : classes.back().ifaces) {
            const std::string d = "L" + i + ";";
            if (classes.size() <= 1) cons.str(d);
            classTypes[classes.size()].push_back(d);
        }
        if (classes.size() > 1) classTypes[classes.size()].push_back("L" + classes.back().name + ";");
    }

    void member(ClassDecl& c) {
        const int startLine = L.peek().line;
        uint32_t flags = modifiers();
        if (c.isInterface) flags |= 0;
        // constructor: Name (
        const std::string simple = c.name.substr(c.name.rfind('.') + 1);
        if (L.peek().k == T_ID && L.peek().s == simple && L.isOp("(", 1)) {
            L.next();
            MethodDecl m;
            m.flags = flags;
            m.isCtor = true;
            m.name = "<init>";
            m.line = startLine;
            params(m);
            m.desc = "(" + paramDescs(m) + ")";
            m.order = c.memberCount++;
            if (L.isOp("{")) m.body = block(true);
            else expect(";");
            c.methods.push_back(std::move(m));
            return;
        }
        // type
        std::string base = ident();
        while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); base += "." + L.next().s; }
        int dims = 0;
        while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
        const std::string name = ident();
        if (L.isOp("(")) {
            MethodDecl m;
            m.flags = flags;
            m.name = name;
            m.line = startLine;
            // Parameters' descriptors are interned before the return type's.
            params(m);
            while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
            m.ret = typeDesc(base, dims);
            m.desc = "(" + paramDescs(m) + ")" + m.ret;
            m.order = c.memberCount++;
            if (L.isOp("{")) m.body = block(true);
            else expect(";");
            c.methods.push_back(std::move(m));
            return;
        }
        // field(s)
        const std::string desc0 = typeDesc(base, dims);
        std::string nm = name;
        for (;;) {
            FieldDecl f;
            f.flags = flags;
            f.name = nm;
            int d2 = dims;
            while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); d2++; }
            f.desc = d2 == dims ? desc0 : typeDesc(base, d2);
            f.line = L.line();
            if (L.isOp("=")) { L.next(); f.init = expr(); }
            f.order = c.memberCount++;
            c.fields.push_back(std::move(f));
            if (L.isOp(",")) { L.next(); nm = ident(); continue; }
            break;
        }
        expect(";");
    }

    void params(MethodDecl& m) {
        expect("(");
        while (!L.isOp(")")) {
            modifiers();
            Param p;
            std::string base = ident();
            while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); base += "." + L.next().s; }
            int dims = 0;
            while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
            p.name = ident();
            while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
            p.desc = typeDesc(base, dims);
            m.params.push_back(p);
            if (L.isOp(",")) L.next();
            else break;
        }
        expect(")");
    }
    static std::string paramDescs(const MethodDecl& m) {
        std::string s;
        for (const Param& p : m.params) s += p.desc;
        return s;
    }

    // ------------------------------------------------------- statements

    std::unique_ptr<Stmt> block(bool methodBody = false) {
        auto s = std::make_unique<Stmt>();
        s->k = SK::Block;
        s->sline = L.line();
        expect("{");
        while (!L.isOp("}")) {
            if (L.peek().k == T_EOF) fail("unexpected end of file in a block");
            s->body.push_back(statement());
            setOuterEnd(*s->body.back(), L.line());
        }
        L.next();
        s->endLine = L.line();
        (void)methodBody;
        return s;
    }

    static void setOuterEnd(Stmt& st, int line) {
        st.outerEnd = line;
        if (st.a && st.a->k != SK::Block) setOuterEnd(*st.a, line);
        if (st.b && st.b->k != SK::Block) setOuterEnd(*st.b, line);
    }

    bool isLocalDecl() {
        const Tok& t = L.peek();
        if (t.k != T_ID) return false;
        if (kPrim.count(t.s)) return t.s != "void" || true;
        static const std::set<std::string> kw = {"return", "if", "while", "for", "do", "switch", "break", "continue",
                                                 "new", "this", "super", "null", "true", "false", "case", "default", "else"};
        if (kw.count(t.s)) return false;
        // Name Name  /  Name[] Name  /  a.b.C Name
        size_t k = 1;
        while (L.isOp(".", k) && L.peek(k + 1).k == T_ID) k += 2;
        while (L.isOp("[", k) && L.isOp("]", k + 1)) k += 2;
        return L.peek(k).k == T_ID;
    }

    SP statement() {
        auto s = std::make_unique<Stmt>();
        const Tok& t = L.peek();
        s->sline = t.line;
        if (t.k == T_OP && t.s == "{") return block();
        if (t.k == T_OP && t.s == ";") { L.next(); s->k = SK::Empty; s->line = L.line(); return s; }
        if (t.k == T_ID) {
            if (t.s == "if") {
                L.next();
                s->k = SK::If;
                expect("(");
                s->e = expr();
                expect(")");
                s->a = statement();
                if (L.isId("else")) {
                    L.next();
                    s->elseLine = L.line();
                    s->b = statement();
                }
                s->endLine = L.line();
                return s;
            }
            if (t.s == "while") {
                L.next();
                s->k = SK::While;
                expect("(");
                s->e = expr();
                expect(")");
                s->line = L.line();
                s->a = statement();
                s->endLine = L.line();
                return s;
            }
            if (t.s == "do") {
                L.next();
                s->k = SK::Do;
                s->a = statement();
                if (!L.isId("while")) fail("expected 'while' after a do body");
                L.next();
                expect("(");
                s->e = expr();
                expect(")");
                s->endLine = L.line();
                expect(";");
                return s;
            }
            if (t.s == "for") {
                L.next();
                s->k = SK::For;
                expect("(");
                if (!L.isOp(";")) {
                    if (isLocalDecl()) s->body.push_back(localDecl());
                    else {
                        for (;;) {
                            auto es = std::make_unique<Stmt>();
                            es->k = SK::Expr;
                            es->e = expr();
                            es->line = L.line();
                            s->body.push_back(std::move(es));
                            if (L.isOp(",")) { L.next(); continue; }
                            break;
                        }
                    }
                }
                expect(";");
                if (!L.isOp(";")) s->e = expr();
                s->line = L.line();
                expect(";");
                if (!L.isOp(")")) {
                    for (;;) {
                        s->update.push_back(expr());
                        if (L.isOp(",")) { L.next(); continue; }
                        break;
                    }
                }
                expect(")");
                s->a = statement();
                s->endLine = L.line();
                return s;
            }
            if (t.s == "switch") {
                L.next();
                s->k = SK::Switch;
                expect("(");
                s->e = expr();
                expect(")");
                expect("{");
                while (!L.isOp("}")) {
                    SwitchCase c;
                    if (L.isId("case")) {
                        L.next();
                        c.label = expr();
                        c.line = L.line();
                        expect(":");
                    } else if (L.isId("default")) {
                        L.next();
                        c.isDefault = true;
                        c.line = L.line();
                        expect(":");
                    } else fail("expected 'case' or 'default'");
                    while (!L.isId("case") && !L.isId("default") && !L.isOp("}"))
                        c.body.push_back(statement());
                    s->cases.push_back(std::move(c));
                }
                L.next();
                s->endLine = L.line();
                return s;
            }
            if (t.s == "return") {
                L.next();
                s->k = SK::Return;
                if (!L.isOp(";")) s->e = expr();
                s->line = L.line();
                expect(";");
                s->endLine = L.line();
                return s;
            }
            if (t.s == "break" || t.s == "continue") {
                s->k = t.s == "break" ? SK::Break : SK::Continue;
                L.next();
                s->line = L.line();
                expect(";");
                return s;
            }
            if ((t.s == "super" || t.s == "this") && L.isOp("(", 1)) {
                s->k = SK::CtorCall;
                s->isSuper = t.s == "super";
                L.next();
                s->args = arguments();
                s->line = L.line();
                expect(";");
                return s;
            }
            if (isLocalDecl()) {
                SP d = localDecl();
                expect(";");
                return d;
            }
        }
        s->k = SK::Expr;
        s->e = expr();
        s->line = L.line();
        expect(";");
        return s;
    }

    SP localDecl() {
        auto s = std::make_unique<Stmt>();
        s->k = SK::Local;
        s->sline = L.peek().line;
        std::string base = ident();
        while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); base += "." + L.next().s; }
        int dims = 0;
        while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
        for (;;) {
            Declarator d;
            d.sline = L.line();
            d.name = ident();
            int d2 = dims;
            while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); d2++; }
            d.line = L.line();
            // The declared type is interned after the initialiser has been
            // read: `Thread t = new SetAgain(...)` puts SetAgain first.
            if (L.isOp("=")) { L.next(); d.init = expr(); }
            d.desc = typeDesc(base, d2);
            s->decls.push_back(std::move(d));
            if (L.isOp(",")) { L.next(); continue; }
            break;
        }
        s->line = L.line();
        return s;
    }

    // ------------------------------------------------------ expressions

    std::vector<EP> arguments() {
        std::vector<EP> a;
        expect("(");
        while (!L.isOp(")")) {
            a.push_back(expr());
            if (L.isOp(",")) L.next();
            else break;
        }
        expect(")");
        return a;
    }

    EP mk(EK k) { auto e = std::make_unique<Expr>(); e->k = k; e->sline = L.line(); return e; }

    EP expr() { return assignment(); }

    EP assignment() {
        EP lhs = conditional();
        static const std::map<std::string, int> asg = {
            {"=", 35}, {"*=", 36}, {"/=", 37}, {"%=", 38}, {"+=", 39}, {"-=", 40},
            {"<<=", 41}, {">>=", 42}, {">>>=", 43}, {"&=", 50}, {"^=", 51}, {"|=", 46}};
        const Tok& t = L.peek();
        if (t.k == T_OP) {
            auto it = asg.find(t.s);
            if (it != asg.end()) {
                L.next();
                EP rhs = assignment();
                EP e = mk(EK::Assign);
                e->op = it->second;
                e->kids.push_back(std::move(lhs));
                e->kids.push_back(std::move(rhs));
                e->line = L.line();
                return e;
            }
        }
        return lhs;
    }

    EP conditional() {
        EP c = binary(0);
        if (L.isOp("?")) {
            L.next();
            EP a = assignment();
            expect(":");
            EP b = conditional();
            EP e = mk(EK::Cond);
            e->kids.push_back(std::move(c));
            e->kids.push_back(std::move(a));
            e->kids.push_back(std::move(b));
            e->line = L.line();
            return e;
        }
        return c;
    }

    // Precedence climbing. Levels, low to high.
    struct BinOp { const char* s; int level; int sel; };
    static const BinOp* binop(const Tok& t) {
        static const BinOp ops[] = {
            {"||", 0, 1}, {"&&", 1, 2}, {"|", 2, 3}, {"^", 3, 4}, {"&", 4, 5},
            {"==", 5, 7}, {"!=", 5, 6},
            {"<", 6, 11}, {">", 6, 10}, {"<=", 6, 9}, {">=", 6, 8},
            {"<<", 7, 14}, {">>", 7, 13}, {">>>", 7, 12},
            {"+", 8, 16}, {"-", 8, 15},
            {"*", 9, 19}, {"/", 9, 18}, {"%", 9, 17}, {nullptr, 0, 0}};
        if (t.k != T_OP) return nullptr;
        for (const BinOp* o = ops; o->s; o++) if (t.s == o->s) return o;
        return nullptr;
    }

    EP binary(int minLevel) {
        EP lhs = unary();
        for (;;) {
            const Tok& t = L.peek();
            if (t.k == T_ID && t.s == "instanceof" && minLevel <= 6) {
                L.next();
                EP e = mk(EK::InstanceOf);
                e->tdesc = parseType(true);      // unlike a cast, interned as parsed
                e->kids.push_back(std::move(lhs));
                e->line = L.line();
                lhs = std::move(e);
                continue;
            }
            const BinOp* o = binop(t);
            if (!o || o->level < minLevel) break;
            L.next();
            EP rhs = binary(o->level + 1);
            EP e = mk(EK::Binary);
            e->op = o->sel;
            e->kids.push_back(std::move(lhs));
            e->kids.push_back(std::move(rhs));
            e->line = L.line();
            lhs = std::move(e);
        }
        return lhs;
    }

    bool castAhead() {
        // ( Type ) followed by something that can start an operand
        if (!L.isOp("(")) return false;
        size_t k = 1;
        const Tok& t = L.peek(k);
        if (t.k != T_ID) return false;
        const bool prim = kPrim.count(t.s) > 0;
        k++;
        while (L.isOp(".", k) && L.peek(k + 1).k == T_ID) k += 2;
        while (L.isOp("[", k) && L.isOp("]", k + 1)) k += 2;
        if (!L.isOp(")", k)) return false;
        if (prim) return true;
        // a class name must start with a capital letter and be followed by an operand
        const Tok& n = L.peek(k + 1);
        if (n.k == T_ID || n.k == T_INT || n.k == T_FLOAT || n.k == T_STR || n.k == T_RID) return true;
        if (n.k == T_OP && (n.s == "(")) return true;
        return false;
    }

    EP unary() {
        const Tok& t = L.peek();
        if (t.k == T_OP) {
            if (t.s == "-" || t.s == "!" || t.s == "~" || t.s == "+") {
                const std::string s = t.s;
                L.next();
                EP x = unary();
                if (s == "+") return x;
                EP e = mk(EK::Unary);
                e->op = s == "-" ? 22 : s == "!" ? 21 : 20;
                e->kids.push_back(std::move(x));
                e->line = L.line();
                return e;
            }
            if (t.s == "++" || t.s == "--") {
                const bool up = t.s == "++";
                L.next();
                EP x = unary();
                EP e = mk(EK::IncDec);
                e->op = up ? 25 : 26;
                e->kids.push_back(std::move(x));
                e->line = L.line();
                return e;
            }
            if (t.s == "(" && castAhead()) {
                L.next();
                EP e = mk(EK::Cast);
                e->tdesc = parseType(false);
                expect(")");
                e->kids.push_back(unary());
                e->line = L.line();
                return e;
            }
        }
        return postfix(primary());
    }

    EP primary() {
        const Tok t = L.peek();
        if (t.k == T_INT) { L.next(); EP e = mk(EK::Int); e->iv = t.iv; e->line = L.line(); return e; }
        if (t.k == T_CHAR) { L.next(); EP e = mk(EK::Int); e->iv = t.iv; e->line = L.line(); return e; }
        if (t.k == T_FLOAT) { L.next(); EP e = mk(EK::Float); e->fv = t.fv; e->text = t.s; e->line = L.line(); return e; }
        if (t.k == T_STR) { L.next(); EP e = mk(EK::Str); e->name = t.s; e->line = L.line(); return e; }
        if (t.k == T_OP && t.s == "(") {
            L.next();
            EP x = expr();
            expect(")");
            EP e = mk(EK::Paren);
            e->kids.push_back(std::move(x));
            e->line = L.line();
            return e;
        }
        if (t.k == T_ID) {
            if (t.s == "true" || t.s == "false") { L.next(); EP e = mk(EK::Bool); e->iv = t.s == "true"; e->line = L.line(); return e; }
            if (t.s == "null") { L.next(); EP e = mk(EK::Null); e->line = L.line(); return e; }
            if (t.s == "this") { L.next(); EP e = mk(EK::This); e->line = L.line(); return e; }
            if (t.s == "super" && L.isOp(".", 1)) {
                L.next(); L.next();
                EP e = mk(EK::SuperCall);
                e->name = ident();
                L.peek();
                e->nline = L.line();
                e->args = arguments();
                e->line = L.line();
                return e;
            }
            if (t.s == "new") {
                L.next();
                std::string base = ident();
                while (L.isOp(".") && L.peek(1).k == T_ID) { L.next(); base += "." + L.next().s; }
                if (L.isOp("[")) {
                    EP e = mk(EK::NewArray);
                    L.next();
                    EP n = expr();
                    expect("]");
                    int dims = 1;
                    while (L.isOp("[") && L.isOp("]", 1)) { L.next(); L.next(); dims++; }
                    e->tdesc = typeDesc(base, dims);
                    e->kids.push_back(std::move(n));
                    e->line = L.line();
                    return e;
                }
                EP e = mk(EK::New);
                e->tdesc = typeDesc(base, 0);
                e->args = arguments();
                e->line = L.line();
                return e;
            }
            // Resource literal: name(.name)* : 0x...r
            {
                size_t k = 1;
                while (L.isOp(".", k) && L.peek(k + 1).k == T_ID) k += 2;
                if (L.isOp(":", k) && L.peek(k + 1).k == T_RID) {
                    std::string path = L.next().s;
                    while (L.isOp(".")) { L.next(); path += "\\" + L.next().s; }
                    L.next();                    // :
                    const Tok r = L.next();
                    EP e = mk(EK::Rid);
                    e->name = path + ".rpk";
                    e->iv = r.iv;
                    e->line = L.line();
                    return e;
                }
            }
            L.next();
            if (L.isOp("(")) {
                EP e = mk(EK::Call);
                e->name = t.s;
                e->nline = L.line();
                e->args = arguments();
                e->line = L.line();
                return e;
            }
            EP e = mk(EK::Name);
            e->name = t.s;
            e->line = L.line();
            return e;
        }
        throw CompileError(t.line, "unexpected '" + t.s + "'");
    }

    EP postfix(EP e) {
        for (;;) {
            if (L.isOp(".")) {
                L.next();
                const std::string n = ident();
                if (L.isOp("(")) {
                    EP c = mk(EK::Call);
                    c->name = n;
                    c->nline = L.line();
                    c->hasRecv = true;
                    c->kids.push_back(std::move(e));
                    c->args = arguments();
                    c->line = L.line();
                    e = std::move(c);
                } else {
                    EP f = mk(EK::Field);
                    f->name = n;
                    f->hasRecv = true;
                    f->kids.push_back(std::move(e));
                    f->line = L.line();
                    e = std::move(f);
                }
                continue;
            }
            if (L.isOp("[")) {
                L.next();
                EP i = expr();
                expect("]");
                EP x = mk(EK::Index);
                x->kids.push_back(std::move(e));
                x->kids.push_back(std::move(i));
                x->line = L.line();
                e = std::move(x);
                continue;
            }
            if (L.isOp("++") || L.isOp("--")) {
                const bool up = L.peek().s == "++";
                L.next();
                EP x = mk(EK::IncDec);
                x->op = up ? 23 : 24;
                x->kids.push_back(std::move(e));
                x->line = L.line();
                e = std::move(x);
                continue;
            }
            break;
        }
        return e;
    }
};

// ---------------------------------------------------------------- codegen

struct Node { uint8_t op; uint16_t line; uint32_t imm; bool hasImm; };

// Late constants: interned after every tree is generated, in tree order.
struct Late { enum K { None, Str, Rid, Name } k = None; std::string s; uint32_t id = 0; };

struct Tree {
    std::vector<Node> nodes;
    std::vector<Late> late;          // parallel to nodes
    std::map<size_t, std::string> ftext;   // float literal source text, by node (diagnostics)
};

bool hasImmOp(uint8_t op) {
    static const uint8_t kImm[] = {0x01,0x02,0x03,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0D,0x0E,0x11,0x12,
                                   0x14,0x15,0x16,0x17,0x19,0x1A,0x1B,0x1C,0x25,0x26,0x27};
    for (uint8_t c : kImm) if (c == op) return true;
    return false;
}

// What is known about a class: from the lookup, or declared in this file.
struct Hier {
    const ClassLookup& lookup;
    const std::vector<ClassInfo>& local;
    const ClassInfo* find(const std::string& n) const {
        for (const ClassInfo& c : local) if (c.name == n) return &c;
        return lookup(n);
    }
    bool isSub(const std::string& c, const std::string& base) const {
        std::string k = c;
        for (int guard = 0; !k.empty() && guard < 64; guard++) {
            if (k == base) return true;
            const ClassInfo* ci = find(k);
            if (!ci) return false;
            for (const std::string& i : ci->ifaces) if (i == base) return true;
            k = ci->super;
        }
        return false;
    }
    // A field visible from class c: the class that declares it.
    const ClassInfo::Member* field(const std::string& c, const std::string& name, std::string* declaring) const {
        std::string k = c;
        for (int guard = 0; !k.empty() && guard < 64; guard++) {
            const ClassInfo* ci = find(k);
            if (!ci) return nullptr;
            for (const ClassInfo::Member& f : ci->fields)
                if (f.name == name) { if (declaring) *declaring = k; return &f; }
            for (const std::string& i : ci->ifaces) {
                const ClassInfo::Member* m = field(i, name, declaring);
                if (m) return m;
            }
            k = ci->super;
        }
        return nullptr;
    }
};

std::vector<std::string> splitParams(const std::string& desc) {
    std::vector<std::string> out;
    size_t i = desc.find('(');
    if (i == std::string::npos) return out;
    i++;
    while (i < desc.size() && desc[i] != ')') {
        size_t b = i;
        while (desc[i] == '[') i++;
        if (desc[i] == 'L') { i = desc.find(';', i); if (i == std::string::npos) break; }
        i++;
        out.push_back(desc.substr(b, i - b));
    }
    return out;
}
std::string retOf(const std::string& desc) {
    const size_t i = desc.find(')');
    return i == std::string::npos ? std::string() : desc.substr(i + 1);
}
std::string classOfDesc(const std::string& d) {
    if (d.size() > 2 && d[0] == 'L' && d.back() == ';') return d.substr(1, d.size() - 2);
    return "";
}

class Gen {
public:
    Gen(ConsPool& c, const Hier& h, Parser& p, const ClassDecl& cd) : cons(c), H(h), P(p), cls(cd) {}

    Tree method(const MethodDecl& m) {
        t = Tree();
        scopes.clear();
        scopes.emplace_back();
        nextSlot = 0;
        maxSlot = 0;
        isStatic = (m.flags & 0x08) != 0;
        if (!isStatic) declare("this", "L" + cls.name + ";");
        // Arguments occupy locals in reverse order: the first at the highest
        // index (see VM::invoke).
        const size_t n = m.params.size();
        std::vector<int> slots(n);
        for (size_t i = 0; i < n; i++) slots[n - 1 - i] = 0;
        {
            const int base = nextSlot;
            for (size_t i = 0; i < n; i++) {
                Local l; l.slot = base + (int)(n - 1 - i); l.desc = m.params[i].desc;
                scopes.back()[m.params[i].name] = l;
                scopeOrder.push_back(l.slot);
            }
            nextSlot = base + (int)n;
            maxSlot = std::max(maxSlot, nextSlot);
        }
        retDesc = m.ret;
        ctor = m.isCtor;
        // A constructor that does not start with this(...) or super(...)
        // calls super() first.
        if (ctor && (m.body->body.empty() || m.body->body[0]->k != SK::CtorCall)) {
            // At the line of whatever follows the `{`: the parser looked at
            // it to see whether it was this(...) or super(...).
            const int ln = m.body->body.empty() ? m.body->endLine : m.body->body[0]->sline;
            emit(0x27, ln, 0);
            emit(0x23, ln);
            emit(0x08, ln, 34);
        }
        blockBody(*m.body, true);
        nlocals = maxSlot;
        return std::move(t);
    }

    Tree fieldInit(const FieldDecl& f) {
        t = Tree();
        scopes.clear();
        scopes.emplace_back();
        nextSlot = 0; maxSlot = 0;
        isStatic = (f.flags & 0x08) != 0;
        value(*f.init);
        emit(0x10, f.init->line);
        return std::move(t);
    }

    int nlocals = 0;
    std::vector<std::string> warnings;

private:
    ConsPool& cons;
    const Hier& H;
    Parser& P;
    const ClassDecl& cls;
    Tree t;
    struct Local { int slot = 0; std::string desc; };
    std::vector<std::map<std::string, Local>> scopes;
    std::vector<int> scopeOrder;
    int nextSlot = 0, maxSlot = 0;
    bool isStatic = false, ctor = false;
    std::string retDesc;
    struct Loop { std::vector<size_t> breaks, continues; bool isSwitch = false; size_t scopeDepth = 0; };
    std::vector<Loop> loops;

    // A loop's two jumps carry the line the lexer is on when the next node
    // after the loop is generated: in the original they are fixed up then.
    std::vector<size_t> pendingLine;
    size_t emit(uint8_t op, int line, uint32_t imm = 0) {
        Node n; n.op = op; n.line = (uint16_t)line; n.imm = imm; n.hasImm = hasImmOp(op);
        for (size_t p : pendingLine) t.nodes[p].line = (uint16_t)line;
        pendingLine.clear();
        t.nodes.push_back(n);
        t.late.push_back(Late());
        return t.nodes.size() - 1;
    }
    size_t emitLate(uint8_t op, int line, Late l) {
        const size_t i = emit(op, line, 0);
        t.late[i] = l;
        return i;
    }
    void patch(size_t at, size_t target, int line) {
        t.nodes[at].imm = (uint32_t)(int32_t)((int64_t)target - (int64_t)at);
        t.nodes[at].line = (uint16_t)line;
    }

    // ---------------------------------------------------------- locals
    int declare(const std::string& name, const std::string& desc) {
        Local l; l.slot = nextSlot++; l.desc = desc;
        scopes.back()[name] = l;
        maxSlot = std::max(maxSlot, nextSlot);
        return l.slot;
    }
    const Local* findLocal(const std::string& name) const {
        for (size_t i = scopes.size(); i-- > 0;) {
            auto it = scopes[i].find(name);
            if (it != scopes[i].end()) return &it->second;
        }
        return nullptr;
    }
    // Slots of the locals in scopes from `depth` up, highest first.
    std::vector<int> slotsFrom(size_t depth) const {
        std::vector<int> v;
        for (size_t i = depth; i < scopes.size(); i++)
            for (auto& kv : scopes[i]) v.push_back(kv.second.slot);
        std::sort(v.rbegin(), v.rend());
        return v;
    }
    void release(const std::vector<int>& slots, int line) {
        for (int s : slots) emit(0x03, line, (uint32_t)s);
    }
    void pushScope() { scopes.emplace_back(); }
    void popScope(int line, bool emitRelease) {
        std::vector<int> v;
        for (auto& kv : scopes.back()) v.push_back(kv.second.slot);
        std::sort(v.rbegin(), v.rend());
        if (emitRelease) release(v, line);
        nextSlot -= (int)v.size();
        scopes.pop_back();
    }

    // ------------------------------------------------------ statements
    bool reachable = true;

    void blockBody(const Stmt& b, bool top) {
        reachable = true;
        for (const SP& s : b.body) stmt(*s);
        if (top) {
            // Falling off the end closes the body's scope (0x29; 0x2A in a
            // constructor) and, in a method, goes to the epilogue (0x2B) as
            // a return does; the epilogue releases every local.
            const std::vector<int> all = slotsFrom(0);
            if (reachable) {
                emit(ctor ? 0x2A : 0x29, b.endLine);
                release(all, b.endLine);
                if (!ctor) emit(0x2B, b.endLine);
            }
            release(all, b.endLine);
        }
    }

    static int jl(const Stmt& s) { return s.outerEnd ? s.outerEnd : s.endLine; }

    void stmt(const Stmt& s) {
        switch (s.k) {
        case SK::Block: {
            pushScope();
            for (const SP& c : s.body) stmt(*c);
            popScope(s.endLine, true);
            break;
        }
        case SK::Empty: break;
        case SK::Local:
            for (const Declarator& d : s.decls) {
                const int slot = declare(d.name, d.desc);
                emit(0x02, d.line, (uint32_t)slot);
                emit(0x06, d.line, cons.str(d.desc));
                if (d.init) {
                    emit(0x2C, d.line);
                    value(*d.init);
                    emit(0x2D, d.init->line);
                }
            }
            break;
        case SK::Expr:
            effect(*s.e, s.line);
            break;
        case SK::CtorCall: {
            for (const EP& a : s.args) value(*a);
            emit(0x27, s.line, (uint32_t)s.args.size());
            emit(s.isSuper ? 0x23 : 0x22, s.line);
            emit(0x08, s.line, 34);
            break;
        }
        case SK::If: {
            value(*s.e);
            const size_t jf = emit(0x15, jl(s));
            stmt(*s.a);
            const bool thenReach = reachable;
            reachable = true;
            if (s.b) {
                const size_t j = emit(0x14, jl(s));
                patch(jf, t.nodes.size(), jl(s));
                stmt(*s.b);
                patch(j, t.nodes.size(), jl(s));
                reachable = thenReach || reachable;
            } else {
                patch(jf, t.nodes.size(), jl(s));
                reachable = true;
            }
            break;
        }
        case SK::While: {
            const size_t top = t.nodes.size();
            value(*s.e);
            const size_t jf = emit(0x15, jl(s));
            loops.emplace_back();
            loops.back().scopeDepth = scopes.size();
            stmt(*s.a);
            const size_t cont = t.nodes.size();
            const size_t back = emit(0x14, jl(s));
            patch(back, top, jl(s));
            patch(jf, t.nodes.size(), jl(s));
            for (size_t b : loops.back().breaks) patch(b, t.nodes.size(), t.nodes[b].line);
            for (size_t c : loops.back().continues) patch(c, cont, t.nodes[c].line);
            loops.pop_back();
            reachable = true;
            break;
        }
        case SK::Do: {
            const size_t top = t.nodes.size();
            loops.emplace_back();
            loops.back().scopeDepth = scopes.size();
            stmt(*s.a);
            const size_t cont = t.nodes.size();
            value(*s.e);
            const size_t back = emit(0x16, jl(s));
            patch(back, top, jl(s));
            for (size_t b : loops.back().breaks) patch(b, t.nodes.size(), t.nodes[b].line);
            for (size_t c : loops.back().continues) patch(c, cont, t.nodes[c].line);
            loops.pop_back();
            reachable = true;
            break;
        }
        case SK::For: {
            pushScope();
            for (const SP& i : s.body) stmt(*i);
            const size_t top = t.nodes.size();
            size_t jf = (size_t)-1;
            if (s.e) {
                value(*s.e);
                jf = emit(0x15, jl(s));
            }
            loops.emplace_back();
            loops.back().scopeDepth = scopes.size();
            stmt(*s.a);
            const size_t cont = t.nodes.size();
            for (const EP& u : s.update) effect(*u, s.line);
            const size_t back = emit(0x14, jl(s));
            patch(back, top, jl(s));
            if (jf != (size_t)-1) patch(jf, t.nodes.size(), jl(s));
            for (size_t b : loops.back().breaks) patch(b, t.nodes.size(), t.nodes[b].line);
            for (size_t c : loops.back().continues) patch(c, cont, t.nodes[c].line);
            loops.pop_back();
            popScope(s.endLine, true);
            reachable = true;
            break;
        }
        case SK::Switch: {
            value(*s.e);
            std::vector<size_t> caseJumps;
            for (const SwitchCase& c : s.cases) {
                if (c.isDefault) { caseJumps.push_back((size_t)-1); continue; }
                value(*c.label);
                caseJumps.push_back(emit(0x17, s.endLine));
            }
            emit(0x18, s.endLine);
            const size_t toDefault = emit(0x14, s.endLine);
            loops.emplace_back();
            loops.back().isSwitch = true;
            loops.back().scopeDepth = scopes.size();
            size_t defaultAt = (size_t)-1;
            for (size_t i = 0; i < s.cases.size(); i++) {
                const SwitchCase& c = s.cases[i];
                if (c.isDefault) defaultAt = t.nodes.size();
                else patch(caseJumps[i], t.nodes.size(), s.endLine);
                for (const SP& b : c.body) stmt(*b);
            }
            const size_t end = t.nodes.size();
            patch(toDefault, defaultAt == (size_t)-1 ? end : defaultAt, s.endLine);
            for (size_t b : loops.back().breaks) patch(b, end, t.nodes[b].line);
            loops.pop_back();
            reachable = true;
            break;
        }
        case SK::Return: {
            // The value, the return, every local released, and the jump to
            // the epilogue.
            // A bare `return;` is the end of the body reached early: the
            // scope closes and the jump to the epilogue follows, with no
            // return node.
            if (s.e) { value(*s.e); emit(0x28, s.line); }
            else emit(ctor ? 0x2A : 0x29, s.line);
            release(slotsFrom(0), s.line);
            emit(0x2B, s.line);
            reachable = false;
            break;
        }
        // Leaving a loop's body early releases what the body has declared.
        case SK::Break: {
            if (loops.empty()) throw CompileError(s.line, "break outside a loop or switch");
            release(slotsFrom(loops.back().scopeDepth), s.line);
            loops.back().breaks.push_back(emit(0x14, s.line));
            reachable = false;
            break;
        }
        case SK::Continue: {
            for (size_t i = loops.size(); i-- > 0;)
                if (!loops[i].isSwitch) {
                    release(slotsFrom(loops[i].scopeDepth), s.line);
                    loops[i].continues.push_back(emit(0x14, s.line));
                    break;
                }
            reachable = false;
            break;
        }
        }
    }

    // ----------------------------------------------------- expressions

    // The static type of an expression, as far as this compiler works it
    // out: "" when unknown. Calls are resolved at compile time only when
    // every argument's type is known and fits.
    std::string typeOf(const Expr& e) {
        switch (e.k) {
        case EK::Int: return "I";
        case EK::Float: return "F";
        case EK::Str: return "Ljava.lang.String;";
        case EK::Bool: return "I";
        case EK::Rid: return "I";
        case EK::This: return "L" + cls.name + ";";
        case EK::Name: {
            if (const Local* l = findLocal(e.name)) return l->desc;
            std::string decl;
            if (const ClassInfo::Member* f = H.field(cls.name, e.name, &decl)) return f->desc;
            return "";
        }
        case EK::Field: {
            const std::string rc = recvClass(*e.kids[0]);
            if (rc.empty()) return "";
            std::string decl;
            if (const ClassInfo::Member* f = H.field(rc, e.name, &decl)) return f->desc;
            return "";
        }
        case EK::Call: {
            std::string owner, desc;
            if (resolveCall(e, owner, desc)) return retOf(desc);
            return "";
        }
        default: return "";
        }
    }
    // An argument's type, for picking the method at compile time. Narrower
    // than typeOf: a member read through a receiver (address.address) is
    // not typed here, nor is any operator or `new` - the call then goes by
    // name at run time.
    std::string argType(const Expr& e) {
        if (e.k == EK::Field || e.k == EK::Call) return "";
        if (e.k == EK::Null) return "null";
        return typeOf(e);
    }
    // The class an expression names or evaluates to, for member lookup.
    std::string recvClass(const Expr& e) {
        if (e.k == EK::Name && !findLocal(e.name) && !H.field(cls.name, e.name, nullptr)) {
            const std::string c = P.resolveClass(e.name);
            if (!c.empty()) return c;
        }
        return classOfDesc(typeOf(e));
    }
    bool isClassName(const Expr& e) {
        return e.k == EK::Name && !findLocal(e.name) && !H.field(cls.name, e.name, nullptr)
               && !P.resolveClass(e.name).empty();
    }
    bool fits(const std::string& arg, const std::string& param) {
        if (arg.empty()) return false;
        if (arg == param) return true;
        if (arg == "I" && param == "F") return true;             // widening
        // A number passed for a String converts (Text.changeText(day)).
        if ((arg == "I" || arg == "F") && param == "Ljava.lang.String;") return true;
        if (arg == "null") return param[0] == 'L' || param[0] == '[';
        const std::string a = classOfDesc(arg), p = classOfDesc(param);
        if (arg[0] == '[' && p == "java.lang.Object") return true;
        if (!a.empty() && !p.empty()) return p == "java.lang.Object" || H.isSub(a, p);
        return false;
    }
    // A compile-time target: the first method up the chain whose parameters
    // the arguments fit.
    bool resolveCall(const Expr& e, std::string& owner, std::string& desc, bool intern = false) {
        std::string start;
        if (e.hasRecv) {
            start = recvClass(*e.kids[0]);
        } else start = cls.name;
        if (start.empty()) return false;
        // Looking the method up puts the class in the table, whether or not
        // anything ends up referring to it.
        if (intern) cons.cls(start);
        std::vector<std::string> at;
        for (const EP& a : e.args) { at.push_back(argType(*a)); if (at.back().empty()) return false; }
        std::string k = start;
        for (int guard = 0; !k.empty() && guard < 64; guard++) {
            const ClassInfo* ci = H.find(k);
            if (!ci) return false;
            for (const ClassInfo::Member& m : ci->methods) {
                if (m.name != e.name) continue;
                const std::vector<std::string> ps = splitParams(m.desc);
                if (ps.size() != at.size()) continue;
                bool ok = true;
                for (size_t i = 0; i < ps.size() && ok; i++) ok = fits(at[i], ps[i]);
                if (ok) { owner = start; desc = m.desc; return true; }
            }
            k = ci->super;
        }
        return false;
    }

    void literal(uint8_t op, int line, uint32_t imm) {
        emit(0x07, line, 28);
        emit(op, line, imm);
    }

    // A "chain": a root (implicit this field, local, class, `this`) and the
    // members read off it. Its nodes, flattened; false if `e` is not one.
    bool chain(const Expr& e, std::vector<const Expr*>& links) {
        if (e.k == EK::Name || e.k == EK::This) { links.push_back(&e); return true; }
        if (e.k == EK::Field && e.hasRecv) {
            if (!chain(*e.kids[0], links)) return false;
            links.push_back(&e);
            return true;
        }
        return false;
    }

    // Emit one chain link (not a call).
    void link(const Expr& e, const std::string& recvCls, bool first, const std::string& recvDesc = "") {
        if (e.k == EK::This) {
            cons.str("L" + cls.name + ";");      // its type, interned as it is compiled
            emit(0x01, e.line, 0);
            return;
        }
        if (e.k == EK::Name && first) {
            if (const Local* l = findLocal(e.name)) { emit(0x01, e.line, (uint32_t)l->slot); return; }
            std::string decl;
            if (const ClassInfo::Member* f = H.field(cls.name, e.name, &decl)) {
                const std::string on = f->isStatic ? decl : cls.name;
                emit(0x1B, e.line, cons.ref(on, e.name, f->desc));
                return;
            }
            const std::string c = P.resolveClass(e.name);
            if (!c.empty()) { emit(0x19, e.line, cons.cls(c)); return; }
            throw CompileError(e.line, "unknown name '" + e.name + "'");
        }
        // A known array's length: a field of the array type itself.
        if (!recvDesc.empty() && recvDesc[0] == '[' && e.name == "length") {
            // The class is the descriptor with an object type's L...; taken
            // off: [I, [java.util.resource.ResourceRef.
            std::string an = recvDesc;
            const size_t lp = an.find('L');
            if (lp != std::string::npos && an.back() == ';') an = an.substr(0, lp) + an.substr(lp + 1, an.size() - lp - 2);
            emit(0x1B, e.line, cons.ref(an, "length", "I"));
            return;
        }
        // A field read off recvCls: a static names the class that declares
        // it, an instance field the receiver's type. Looking it up puts the
        // receiver's class in the table first.
        if (!recvCls.empty()) cons.cls(recvCls);
        std::string decl;
        const ClassInfo::Member* f = recvCls.empty() ? nullptr : H.field(recvCls, e.name, &decl);
        if (f) { emit(0x1B, e.line, cons.ref(f->isStatic ? decl : recvCls, e.name, f->desc)); return; }
        if (!recvCls.empty() && H.find(recvCls)) {
            // The engine's compiler reports this and carries on, emitting a
            // by-name invoke for the member (Catalog's `tire.wheel_radius` on
            // a Part).
            warnings.push_back(std::to_string(e.line) + ": Unknown field name \"" + e.name + "\" in \"" + recvCls + "\"");
            emitLate(0x12, e.line, Late{Late::Name, e.name, 0});
            return;
        }
        emitLate(0x1C, e.line, Late{Late::Name, e.name, 0});
    }

    // Emit a chain's nodes (with the member marker when it is longer than
    // one link). `extra` counts a call that ends the group.
    void emitChain(const std::vector<const Expr*>& links, int extra, int line) {
        const size_t n = links.size() + (size_t)extra;
        if (n > 1 || (extra && !links.empty())) emit(0x11, line, (uint32_t)n);
        std::string rc, rd;
        for (size_t i = 0; i < links.size(); i++) {
            const Expr& l = *links[i];
            link(l, rc, i == 0, rd);
            if (i == 0) { rc = recvClass(l); rd = isClassName(l) ? "" : typeOf(l); }
            else {
                std::string decl;
                const ClassInfo::Member* f = rc.empty() ? nullptr : H.field(rc, l.name, &decl);
                rd = f ? f->desc : (l.name == "length" && !rd.empty() && rd[0] == '[' ? "I" : "");
                rc = classOfDesc(rd);
            }
        }
    }

    // A call. `used`: its value is taken (op 27 follows) rather than dropped.
    // Compile into a side buffer: the receiver is generated (and its
    // constants interned) before the method is looked up, but its nodes
    // follow the argument count and the call marker.
    Tree side(const std::function<void()>& fn) {
        Tree saved = std::move(t);
        t = Tree();
        fn();
        Tree out = std::move(t);
        t = std::move(saved);
        return out;
    }
    void append(const Tree& b) {
        const size_t base = t.nodes.size();
        t.nodes.insert(t.nodes.end(), b.nodes.begin(), b.nodes.end());
        t.late.insert(t.late.end(), b.late.begin(), b.late.end());
        for (auto& kv : b.ftext) t.ftext[base + kv.first] = kv.second;
    }

    void call(const Expr& e, bool used, int stmtLine) {
        (void)stmtLine;
        for (const EP& a : e.args) value(*a);
        std::vector<const Expr*> links;
        const bool simple = !e.hasRecv || chain(*e.kids[0], links);
        // The receiver and the invoke carry the line of the method's name;
        // the argument count and the call marker the line after the
        // arguments.
        const int nl = e.nline ? e.nline : e.line;
        Tree recv;
        if (simple) { if (!links.empty()) recv = side([&] { emitChain(links, 1, nl); }); }
        else recv = side([&] { value(*e.kids[0]); });
        // A call on anything but a plain chain - another call's result, a
        // cast, a parenthesised expression - always goes by name.
        std::string owner, desc;
        const bool resolved = simple && resolveCall(e, owner, desc, true);
        emit(0x27, e.line, (uint32_t)e.args.size());
        if (simple) {
            emit(0x24, e.line);
            if (resolved) {
                append(recv);
                emit(0x1A, nl, cons.ref(owner, e.name, desc));
            } else {
                if (links.empty()) emit(0x11, nl, 1);
                else append(recv);
                emitLate(0x12, nl, Late{Late::Name, e.name, 0});
            }
        } else {
            append(recv);
            if (resolved) emit(0x1A, nl, cons.ref(owner, e.name, desc));
            else emitLate(0x25, nl, Late{Late::Name, e.name, 0});
        }
        if (used) emit(0x07, e.line, 27);
    }

    void lvalue(const Expr& e) {
        switch (e.k) {
        case EK::Name: case EK::Field: case EK::This: {
            std::vector<const Expr*> links;
            if (chain(e, links)) { emitChain(links, 0, e.line); return; }
            value(*e.kids[0]);
            emitLate(0x1C, e.line, Late{Late::Name, e.name, 0});
            return;
        }
        case EK::Index:
            value(*e.kids[1]);
            value(*e.kids[0]);
            emit(0x20, e.line);
            return;
        case EK::Paren:
            lvalue(*e.kids[0]);
            return;
        default:
            throw CompileError(e.line, "not assignable");
        }
    }

    void value(const Expr& e) {
        switch (e.k) {
        case EK::Int: literal(0x0B, e.line, (uint32_t)(int32_t)e.iv); return;
        case EK::Float: { float f = (float)e.fv; uint32_t u; std::memcpy(&u, &f, 4); literal(0x0A, e.line, u); t.ftext[t.nodes.size() - 1] = e.text; return; }
        case EK::Bool: literal(0x0D, e.line, e.iv ? 1 : 0); return;
        case EK::Null: emit(0x07, e.line, 28); emit(0x0C, e.line); return;
        case EK::Str: emit(0x07, e.line, 28); emitLate(0x09, e.line, Late{Late::Str, e.name, 0}); return;
        case EK::Rid: emit(0x07, e.line, 28); emitLate(0x0E, e.line, Late{Late::Rid, e.name, (uint32_t)e.iv}); return;
        case EK::Name: case EK::Field: case EK::This: {
            std::vector<const Expr*> links;
            if (chain(e, links)) { emitChain(links, 0, e.line); return; }
            value(*e.kids[0]);
            emitLate(0x1C, e.line, Late{Late::Name, e.name, 0});
            return;
        }
        case EK::Paren: value(*e.kids[0]); return;
        case EK::Call: call(e, true, e.line); return;
        case EK::SuperCall:
            for (const EP& a : e.args) value(*a);
            emit(0x27, e.line, (uint32_t)e.args.size());
            emitLate(0x26, e.nline ? e.nline : e.line, Late{Late::Name, e.name, 0});
            emit(0x07, e.line, 27);
            return;
        case EK::New:
            emit(0x07, e.sline, 30);
            emit(0x06, e.sline, cons.str(e.tdesc));
            for (const EP& a : e.args) value(*a);
            emit(0x27, e.line, (uint32_t)e.args.size());
            emit(0x21, e.line);
            return;
        case EK::NewArray: {
            value(*e.kids[0]);
            emit(0x07, e.line, 31);
            std::string elem = e.tdesc;
            emit(0x06, e.line, cons.str(elem));
            return;
        }
        case EK::Index:
            value(*e.kids[1]);
            value(*e.kids[0]);
            emit(0x20, e.line);
            return;
        case EK::Unary:
            value(*e.kids[0]);
            emit(0x07, e.line, (uint32_t)e.op);
            return;
        case EK::Binary:
            if (e.op == 1 || e.op == 2) {
                value(*e.kids[0]);
                emit(e.op == 2 ? 0x04 : 0x05, e.line);
                const size_t j = emit(0x14, e.line);
                value(*e.kids[1]);
                emit(0x07, e.line, (uint32_t)e.op);
                patch(j, t.nodes.size(), e.line);
                return;
            }
            value(*e.kids[0]);
            value(*e.kids[1]);
            emit(0x07, e.line, (uint32_t)e.op);
            return;
        case EK::Cond:
            value(*e.kids[0]);
            value(*e.kids[1]);
            value(*e.kids[2]);
            emit(0x07, e.line, 0);
            return;
        case EK::Assign:
            value(*e.kids[1]);
            lvalue(*e.kids[0]);
            emit(0x07, e.line, (uint32_t)e.op);
            return;
        case EK::IncDec:
            lvalue(*e.kids[0]);
            emit(0x07, e.line, (uint32_t)e.op);
            return;
        case EK::Cast: {
            value(*e.kids[0]);
            emit(0x07, e.line, 33);
            const std::string c = classOfDesc(e.tdesc);
            if (!c.empty()) emit(0x19, e.line, cons.cls(c));
            else emit(0x06, e.line, cons.str(e.tdesc));
            return;
        }
        case EK::InstanceOf:
            value(*e.kids[0]);
            emit(0x07, e.line, 32);
            emit(0x06, e.line, cons.str(e.tdesc));
            return;
        }
    }

    // An expression statement.
    void effect(const Expr& e, int line) {
        switch (e.k) {
        case EK::Call:
            call(e, false, line);
            emit(0x08, e.line, 27);
            return;
        case EK::SuperCall:
            for (const EP& a : e.args) value(*a);
            emit(0x27, e.line, (uint32_t)e.args.size());
            emitLate(0x26, e.nline ? e.nline : e.line, Late{Late::Name, e.name, 0});
            emit(0x08, e.line, 27);
            return;
        case EK::Assign:
            value(*e.kids[1]);
            lvalue(*e.kids[0]);
            emit(0x08, e.line, (uint32_t)e.op);
            return;
        case EK::IncDec:
            lvalue(*e.kids[0]);
            emit(0x08, e.line, (uint32_t)e.op);
            return;
        default:
            value(e);
            emit(0x08, e.line, 27);
            return;
        }
    }
};

// ----------------------------------------------------------------- writer

void put32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); }

void chunk(std::vector<uint8_t>& out, const char* tag, const std::vector<uint8_t>& body) {
    out.insert(out.end(), tag, tag + 4);
    put32(out, (uint32_t)body.size());
    out.insert(out.end(), body.begin(), body.end());
}

} // namespace

bool compileSource(const std::string& text, const std::string& fileName,
                   const ClassLookup& lookup, Output& out, std::string& err, const PackLookup& packs) {
    try {
        Lexer L(text);
        ConsPool unused;
        // One constant table per class; the parser interns into the first
        // class's table. Files with several classes are rare (and checked).
        ConsPool cons;
        Parser P(L, cons, lookup, fileName);
        // Class names this file declares.
        {
            Lexer pre(text);
            for (;;) {
                const Tok t = pre.next();
                if (t.k == T_EOF) break;
                if (t.k == T_ID && (t.s == "class" || t.s == "interface")) {
                    const Tok n = pre.next();
                    if (n.k == T_ID) P.localClassNames.insert(n.s);
                }
            }
        }
        P.parseFile();
        if (P.classes.empty()) throw CompileError(1, "no class in file");

        // What this file declares, for member lookups.
        std::vector<ClassInfo> infos;
        for (const ClassDecl& c : P.classes) {
            ClassInfo ci;
            ci.name = c.name; ci.super = c.super; ci.ifaces = c.ifaces;
            ci.flags = c.isInterface ? 1 : 0;
            for (const FieldDecl& f : c.fields) ci.fields.push_back({f.name, f.desc, f.flags, (f.flags & 0x08) != 0});
            for (const MethodDecl& m : c.methods) ci.methods.push_back({m.name, m.desc, m.flags, (m.flags & 0x08) != 0});
            infos.push_back(ci);
        }
        Hier H{lookup, infos};
        out = Output();
        out.mainClass = P.classes[0].name;
        out.declared = infos;

        for (size_t ci = 0; ci < P.classes.size(); ci++) {
            const ClassDecl& c = P.classes[ci];
            ConsPool own;
            ConsPool& K = ci == 0 ? cons : own;
            if (ci > 0) {
                K.cls(c.name);
                if (!c.super.empty()) K.cls(c.super);
                for (const std::string& i : c.ifaces) K.cls(i);
            }
            // Pass 2: names.
            if (ci > 0) for (const std::string& d : P.classTypes[ci + 1]) K.str(d);
            // Names, in source order of the members: a field's name, a
            // method's descriptor then its name.
            {
                std::vector<std::pair<int, std::pair<bool, size_t>>> ord;
                for (size_t i = 0; i < c.fields.size(); i++) ord.push_back({c.fields[i].order, {true, i}});
                for (size_t i = 0; i < c.methods.size(); i++) ord.push_back({c.methods[i].order, {false, i}});
                std::sort(ord.begin(), ord.end());
                for (auto& o : ord) {
                    if (o.second.first) { K.str(c.fields[o.second.second].name); K.str(c.fields[o.second.second].desc); }
                    else { K.str(c.methods[o.second.second].desc); K.str(c.methods[o.second.second].name); }
                }
            }
            // Trees are numbered in source order of the members that have one.
            struct Slot { bool isField; size_t idx; int order; };
            std::vector<Slot> slots;
            for (size_t i = 0; i < c.fields.size(); i++) if (c.fields[i].init) slots.push_back({true, i, c.fields[i].order});
            // Every method has one - a native's is empty.
            for (size_t i = 0; i < c.methods.size(); i++) slots.push_back({false, i, c.methods[i].order});
            std::sort(slots.begin(), slots.end(), [](const Slot& a, const Slot& b) { return a.order < b.order; });
            std::vector<Tree> trees(slots.size());
            std::map<size_t, uint32_t> fieldTree, methodTree;
            std::map<size_t, int> methodLocals;
            for (size_t i = 0; i < slots.size(); i++)
                (slots[i].isField ? fieldTree : methodTree)[slots[i].idx] = (uint32_t)i;
            // Pass 3, in the order the MTHD and FILD tables list members:
            // static methods, instance methods, static fields, instance
            // fields (each in source order).
            Gen G(K, H, P, c);
            for (int phase = 0; phase < 2; phase++)
                for (size_t i = 0; i < c.methods.size(); i++) {
                    if (((c.methods[i].flags & 0x08) != 0) != (phase == 0)) continue;
                    // A native has an empty tree; so does a method whose body
                    // is empty - no epilogue, no locals.
                    if (!c.methods[i].body || (!c.methods[i].isCtor && c.methods[i].body->body.empty())) {
                        methodLocals[i] = 0;
                        continue;
                    }
                    trees[methodTree[i]] = G.method(c.methods[i]);
                    methodLocals[i] = G.nlocals;
                }
            for (int phase = 0; phase < 2; phase++)
                for (size_t i = 0; i < c.fields.size(); i++) {
                    if (((c.fields[i].flags & 0x08) != 0) != (phase == 0)) continue;
                    if (!c.fields[i].init) continue;
                    trees[fieldTree[i]] = G.fieldInit(c.fields[i]);
                }
            if (getenv("SLRR_JC_FLTLOG"))
                for (size_t ti = 0; ti < trees.size(); ti++)
                    for (auto& kv : trees[ti].ftext)
                        std::printf("FLT %zu %zu %s %08x\n", ti, kv.first, kv.second.c_str(), trees[ti].nodes[kv.first].imm);
            for (const std::string& w : G.warnings) out.warnings.push_back(fileName + ":" + w);
            // Pass 4: the literal pool.
            for (Tree& tr : trees)
                for (size_t n = 0; n < tr.nodes.size(); n++) {
                    const Late& l = tr.late[n];
                    if (l.k == Late::Str || l.k == Late::Name) tr.nodes[n].imm = K.str(l.s);
                    else if (l.k == Late::Rid) {
                        // The pack as the engine registered it (its path as it
                        // is on disk); a pack that does not exist compiles to
                        // system.rpk entry 0.
                        if (packs) {
                            const std::string found = packs(l.s);
                            tr.nodes[n].imm = found.empty() ? K.rid("system.rpk", 0) : K.rid(found, l.id);
                        } else tr.nodes[n].imm = K.rid(l.s, l.id);
                    }
                }

            // ---- write
            std::vector<uint8_t> consB, fildB, mthdB, clssB, treeB;
            put32(consB, (uint32_t)K.v.size());
            for (const ConsPool::C& k : K.v) {
                put32(consB, k.tag);
                if (k.tag == 0) {
                    put32(consB, (uint32_t)k.s.size());
                    consB.insert(consB.end(), k.s.begin(), k.s.end());
                    consB.push_back(0);
                } else if (k.tag == 4) put32(consB, k.a);
                else { put32(consB, k.a); put32(consB, k.b); }
            }
            auto members = [&](std::vector<uint8_t>& b, bool fields) {
                for (int phase = 0; phase < 2; phase++) {
                    std::vector<std::vector<uint32_t>> recs;
                    if (fields) {
                        for (size_t i = 0; i < c.fields.size(); i++) {
                            const FieldDecl& f = c.fields[i];
                            const bool st = (f.flags & 0x08) != 0;
                            if (st != (phase == 0)) continue;
                            recs.push_back({f.flags, K.str(f.name), K.str(f.desc), f.init ? fieldTree[i] : 0xFFFFFFFFu});
                        }
                    } else {
                        for (size_t i = 0; i < c.methods.size(); i++) {
                            const MethodDecl& m = c.methods[i];
                            const bool st = (m.flags & 0x08) != 0;
                            if (st != (phase == 0)) continue;
                            recs.push_back({m.flags, K.str(m.name), K.str(m.desc),
                                            methodTree[i], (uint32_t)methodLocals[i]});
                        }
                    }
                    put32(b, (uint32_t)recs.size());
                    for (auto& r : recs) for (uint32_t v : r) put32(b, v);
                }
            };
            if (!c.fields.empty()) members(fildB, true);
            if (!c.methods.empty()) members(mthdB, false);
            put32(clssB, 0xFFFFFFFFu);
            put32(clssB, c.isInterface ? 1u : 0u);
            put32(clssB, K.cls(c.name));
            put32(clssB, c.super.empty() ? 0xFFFFFFFFu : K.cls(c.super));
            put32(clssB, (uint32_t)c.ifaces.size());
            for (const std::string& i : c.ifaces) put32(clssB, K.cls(i));
            put32(treeB, (uint32_t)trees.size());
            for (const Tree& tr : trees) {
                put32(treeB, (uint32_t)tr.nodes.size());
                for (const Node& n : tr.nodes) {
                    treeB.push_back(n.op);
                    treeB.push_back((uint8_t)(n.line & 0xFF));
                    treeB.push_back((uint8_t)(n.line >> 8));
                    if (n.hasImm) put32(treeB, n.imm);
                }
            }
            std::vector<uint8_t>& o = out.bytes;
            o.insert(o.end(), {'T', 'U', 'F', 'A'});
            put32(o, 4);
            put32(o, 72417);
            chunk(o, "CONS", consB);
            if (!c.fields.empty()) chunk(o, "FILD", fildB);
            if (!c.methods.empty()) chunk(o, "MTHD", mthdB);
            chunk(o, "CLSS", clssB);
            if (!trees.empty()) chunk(o, "TREE", treeB);
        }
        return true;
    } catch (const CompileError& e) {
        err = fileName + ":" + std::to_string(e.line) + ": " + e.what();
        return false;
    } catch (const std::exception& e) {
        err = fileName + ": " + e.what();
        return false;
    }
}

} // namespace jc
} // namespace slrr
