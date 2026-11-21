#include "objlib.h"
#include "rpk.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace slrr {

namespace {

// One "key 0x........" value from a record line that starts with key.
bool firstHex(const std::string& body, const char* key, uint32_t& out) {
    const size_t klen = std::strlen(key);
    size_t at = 0;
    while ((at = body.find(key, at)) != std::string::npos) {
        const bool lineStart = at == 0 || body[at - 1] == '\n' || body[at - 1] == '\r';
        at += klen;
        if (!lineStart) continue;
        const size_t h = body.find("0x", at);
        const size_t nl = body.find('\n', at);
        if (h == std::string::npos || (nl != std::string::npos && h > nl)) continue;
        out = (uint32_t)std::strtoul(body.c_str() + h, nullptr, 16);
        return true;
    }
    return false;
}

std::vector<uint32_t> allHex(const std::string& body, const char* key) {
    std::vector<uint32_t> out;
    const size_t klen = std::strlen(key);
    size_t at = 0;
    while ((at = body.find(key, at)) != std::string::npos) {
        const bool lineStart = at == 0 || body[at - 1] == '\n' || body[at - 1] == '\r';
        at += klen;
        if (!lineStart) continue;
        const size_t h = body.find("0x", at);
        const size_t nl = body.find('\n', at);
        if (h == std::string::npos || (nl != std::string::npos && h > nl)) continue;
        out.push_back((uint32_t)std::strtoul(body.c_str() + h, nullptr, 16));
        at = h;
    }
    return out;
}

// Splits on whitespace, dropping anything from a ';' or "//" comment.
std::vector<std::string> tokens(const std::string& line) {
    std::string s = line;
    const size_t semi = s.find(';');
    if (semi != std::string::npos) s = s.substr(0, semi);
    const size_t dbl = s.find("//");
    if (dbl != std::string::npos) s = s.substr(0, dbl);
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++;
        const size_t a = i;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\r') i++;
        if (i > a) out.push_back(s.substr(a, i - a));
    }
    return out;
}

} // namespace

void yprMatrix(const float ypr[3], float m[9]) {
    const float cy = std::cos(ypr[0]), sy = std::sin(ypr[0]);
    const float cp = std::cos(ypr[1]), sp = std::sin(ypr[1]);
    const float cr = std::cos(ypr[2]), sr = std::sin(ypr[2]);
    // Ry(yaw) * Rx(pitch) * Rz(roll), row major.
    const float rz[9] = { cr, -sr, 0,  sr, cr, 0,  0, 0, 1 };
    const float rx[9] = { 1, 0, 0,  0, cp, -sp,  0, sp, cp };
    const float ry[9] = { cy, 0, sy,  0, 1, 0,  -sy, 0, cy };
    float a[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            a[i * 3 + j] = rx[i * 3] * rz[j] + rx[i * 3 + 1] * rz[3 + j] + rx[i * 3 + 2] * rz[6 + j];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m[i * 3 + j] = ry[i * 3] * a[j] + ry[i * 3 + 1] * a[3 + j] + ry[i * 3 + 2] * a[6 + j];
}

void transformPoint(const float m[9], const float t[3], const float p[3], float out[3]) {
    for (int i = 0; i < 3; i++)
        out[i] = m[i * 3] * p[0] + m[i * 3 + 1] * p[1] + m[i * 3 + 2] * p[2] + t[i];
}

void keepTopLod(ObjectDef& def) {
    int top = -1;
    for (const ObjRenderPart& p : def.parts)
        if (p.lodHi > top) top = p.lodHi;
    if (top < 0) return;
    std::vector<ObjRenderPart> keep;
    for (const ObjRenderPart& p : def.parts)
        if (p.lodLo < 0 || (p.lodLo <= top && top <= p.lodHi)) keep.push_back(p);
    if (!keep.empty()) def.parts.swap(keep);
}

bool readObjectDef(const ResourceDB& db, const RpkPack& from, uint32_t gametypeId,
                   const std::string& root, ObjectDef& out) {
    const RpkPack* inPack = nullptr;
    const RpkEntry* e = db.resolve(from, gametypeId, &inPack);
    if (!e || !inPack) return false;
    out.id = gametypeId;
    out.name = e->name;

    const std::string& b = e->body;
    if (b.size() < 9 || std::memcmp(b.data(), "ICFG", 4) != 0) return false;
    uint32_t declared;
    std::memcpy(&declared, b.data() + 4, 4);
    if ((size_t)declared + 8 != b.size()) return false;

    const size_t nul = b.find('\0', 8);
    if (nul == std::string::npos) return false;
    out.type.assign(b, 8, nul - 8);
    const std::string cfg = b.substr(nul + 1);

    ObjRenderPart* cur = nullptr;
    size_t at = 0;
    while (at <= cfg.size()) {
        size_t nl = cfg.find('\n', at);
        if (nl == std::string::npos) nl = cfg.size();
        const std::vector<std::string> t = tokens(cfg.substr(at, nl - at));
        at = nl + 1;
        if (t.empty()) continue;
        std::string k = t[0];
        for (char& c : k) c = (char)std::tolower((unsigned char)c);

        if (k == "bounds" && t.size() >= 7) {
            out.hasBounds = true;
            for (int i = 0; i < 6; i++) out.bounds[i] = std::strtof(t[1 + i].c_str(), nullptr);
            cur = nullptr;
        } else if (k == "render" && t.size() >= 2
                   && t[1].size() > 2 && t[1][0] == '0' && (t[1][1] == 'x' || t[1][1] == 'X')) {
            ObjRenderPart p;
            p.renderId = (uint32_t)std::strtoul(t[1].c_str(), nullptr, 16);
            for (size_t i = 0; i < 6 && 2 + i < t.size(); i++) {
                const float v = std::strtof(t[2 + i].c_str(), nullptr);
                if (i < 3) p.pos[i] = v; else p.rot[i - 3] = v;
            }
            out.parts.push_back(p);
            cur = &out.parts.back();
        } else if (k == "lod" && cur && t.size() >= 3) {
            cur->lodLo = std::atoi(t[1].c_str());
            cur->lodHi = std::atoi(t[2].c_str());
        } else if (k == "flags" && cur && t.size() >= 2) {
            cur->flags = (uint32_t)std::strtof(t[1].c_str(), nullptr);
        } else if (k == "rendertypes" && cur && t.size() >= 2) {
            const size_t want = (size_t)std::strtoul(t[1].c_str(), nullptr, 10);
            cur->variants.clear();
            for (size_t j = 2; j < t.size(); j++)
                cur->variants.push_back((uint32_t)std::strtoul(t[j].c_str(), nullptr, 0));
            // The declared count is the number of SLOTS; a short list is
            // padded with empties, which are losing tickets.
            while (cur->variants.size() < want) cur->variants.push_back(0);
            cur->variants.resize(want);
        } else if (k == "colors" && cur && t.size() >= 2) {
            cur->colours.clear();
            for (size_t j = 2; j < t.size(); j++)
                cur->colours.push_back((uint32_t)std::strtoul(t[j].c_str(), nullptr, 0));
        } else if (k == "eof") {
            break;
        }
    }
    if (out.parts.empty()) return false;
    out.ownerPack = inPack;

    // Each render part: resolve its mesh and texture list the same way a map
    // section's render resource is resolved.
    for (ObjRenderPart& p : out.parts) {
        const RpkPack* rPack = nullptr;
        const RpkEntry* render = db.resolve(*inPack, p.renderId, &rPack);
        if (!render || !rPack) continue;
        uint32_t meshId = 0;
        if (firstHex(render->body, "mesh", meshId)) {
            if (const RpkEntry* mesh = db.resolve(*rPack, meshId)) {
                p.meshPath = mesh->sourceFile();
                if (!p.meshPath.empty())
                    p.meshResolved = resolveCaseInsensitive(root, p.meshPath);
            }
        }
        for (uint32_t tid : allHex(render->body, "texture")) {
            const RpkEntry* tex = db.resolve(*rPack, tid);
            p.texturePaths.push_back(tex ? tex->sourceFile() : std::string());
        }
    }
    return true;
}

} // namespace slrr
