#include "rpkwrite.h"
#include "rpk.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace slrr {

namespace {

void put32(std::vector<unsigned char>& v, uint32_t x) {
    for (int i = 0; i < 4; i++) v.push_back((unsigned char)((x >> (8 * i)) & 0xFF));
}
void put16(std::vector<unsigned char>& v, uint16_t x) {
    for (int i = 0; i < 2; i++) v.push_back((unsigned char)((x >> (8 * i)) & 0xFF));
}

bool writeFile(const std::string& path, const std::vector<unsigned char>& d, std::string* err) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { if (err) *err = "cannot write " + path; return false; }
    const size_t n = std::fwrite(d.data(), 1, d.size(), f);
    std::fclose(f);
    if (n != d.size()) { if (err) *err = "short write to " + path; return false; }
    return true;
}

} // namespace

bool packIsContiguous(const RpkPack& pk) {
    std::vector<std::pair<uint32_t,uint32_t>> b;
    for (const RpkEntry& e : pk.entries)
        if (e.bodySize > 0) b.push_back({e.bodyOff, e.bodySize});
    if (b.empty()) return false;
    std::sort(b.begin(), b.end());
    if (b.back().first + b.back().second != pk.raw.size()) return false;
    uint32_t at = b.front().first;
    for (const auto& x : b) {
        if (x.first != at) return false;
        at = x.first + x.second;
    }
    return true;
}

bool writePack(const RpkPack& pk, const std::vector<std::string>& bodies,
               const std::string& outPath, std::string* err) {
    if (bodies.size() != pk.entries.size()) {
        if (err) *err = "body count does not match the entry count";
        return false;
    }

    if (!packIsContiguous(pk)) {
        // In-place patch: nothing may move, so each body keeps its offset and
        // size and a shorter replacement is padded with newlines.
        std::vector<unsigned char> d = pk.raw;
        // Where each entry's offset and size live in the table, so a body
        // that grew can be relocated without moving anything else.
        std::vector<size_t> fieldAt;
        fieldAt.reserve(pk.entries.size());
        {
            size_t p = 16 + pk.deps.size() * 64 + 16;
            for (const RpkEntry& e : pk.entries) {
                fieldAt.push_back(p + 14);
                p += 23 + e.name.size() + 1 + (e.hasBox ? 48 : 0);
            }
        }
        for (size_t i = 0; i < pk.entries.size(); i++) {
            const RpkEntry& e = pk.entries[i];
            if (bodies[i] == e.body) continue;
            if (bodies[i].size() <= e.bodySize) {
                std::string s = bodies[i];
                while (s.size() < e.bodySize) s += '\n';
                std::memcpy(&d[e.bodyOff], s.data(), e.bodySize);
                continue;
            }
            // A longer body is appended at the end and the entry repointed.
            // Only small text records are ever rewritten this way, and those
            // have no geometry blocks following them, so nothing is orphaned
            // by leaving their old bytes where they are.
            if (fieldAt[i] + 8 > d.size()) {
                if (err) *err = "entry '" + e.name + "': table field out of range";
                return false;
            }
            const uint32_t newOff = (uint32_t)d.size();
            d.insert(d.end(), bodies[i].begin(), bodies[i].end());
            const uint32_t newSize = (uint32_t)bodies[i].size();
            for (int k = 0; k < 4; k++) {
                d[fieldAt[i] + k]     = (unsigned char)((newOff >> (8 * k)) & 0xFF);
                d[fieldAt[i] + 4 + k] = (unsigned char)((newSize >> (8 * k)) & 0xFF);
            }
        }
        return writeFile(outPath, d, err);
    }

    // Full rebuild. The header and the dependency table are copied verbatim;
    // the entry table is re-emitted with fresh body offsets and the bodies
    // are appended in entry order, which is the order the original uses.
    const size_t tableStart = 16 + pk.deps.size() * 64;
    if (tableStart + 16 > pk.raw.size()) { if (err) *err = "pack too short"; return false; }

    std::vector<unsigned char> out(pk.raw.begin(), pk.raw.begin() + tableStart + 16);

    // Two passes: the body offsets depend on the table size, which depends on
    // the names and the instance blocks, so measure the table first.
    size_t tableBytes = 0;
    for (const RpkEntry& e : pk.entries)
        tableBytes += 23 + e.name.size() + 1 + (e.hasBox ? 48 : 0);
    size_t bodyAt = tableStart + 16 + tableBytes;

    for (size_t i = 0; i < pk.entries.size(); i++) {
        const RpkEntry& e = pk.entries[i];
        put32(out, e.typeId);
        put32(out, e.id);
        put16(out, e.tag);
        unsigned char sc[4];
        std::memcpy(sc, &e.scale, 4);
        out.insert(out.end(), sc, sc + 4);
        put32(out, (uint32_t)bodyAt);
        put32(out, (uint32_t)bodies[i].size());
        out.push_back((unsigned char)(e.name.size() + 1));
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.push_back(0);
        if (e.hasBox) {
            unsigned char box[48] = {0};
            std::memcpy(box, e.boxCentre, 12);
            std::memcpy(box + 12, e.boxHalf, 12);
            // The 24 reserved bytes are zero in every instance entry here.
            out.insert(out.end(), box, box + 48);
        }
        bodyAt += bodies[i].size();
    }
    for (const std::string& b : bodies) out.insert(out.end(), b.begin(), b.end());

    return writeFile(outPath, out, err);
}

} // namespace slrr
