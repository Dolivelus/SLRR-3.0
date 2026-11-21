// SLRR's RPAK resource database.
//
// A .rpk is a MANIFEST, not an archive. Each entry is a short text record of
// key-value lines; the actual assets are the .dds / .SCX / .wav files on disk
// that those records name with "sourcefile".
//
// Layout (decoded from the install, every one of its 87 packs parses):
//
//   0x00  "RPAK"
//   0x04  u32 version (0x200)
//   0x08  u32 ndeps
//   0x0C  u32 0
//         ndeps x 64-byte dependency records:
//              u32  pack slot in the HIGH half
//              char name[60]  NUL-padded
//         16-byte table header, entry count at +4
//         entries:
//              u32  type_id    resource id of this entry's TYPE
//              u32  id         this entry's own id (the low half of its rid)
//              u16  tag        category in the high bits:
//                                0x000 declared type  (typ_*)
//                                0x100 instance       (ins_*), +48 bytes
//                                0x400 resource       (res_*)
//              f32  scale
//              u32  offset, u32 size    the record body, in this file
//              u8   namelen (incl. NUL), char name[]
//         the body region the offsets point into
//
// Resource ids are (pack << 16) | id, and the pack half is PACK-LOCAL: it
// indexes this file's own dependency table. That is what the save-time fixup
// tables decoded earlier exist to rewrite, and what makes a .rpk relocatable.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace slrr {

struct RpkEntry {
    uint32_t typeId = 0;       // resource id of the type
    uint32_t id = 0;           // this entry's id
    // The u16 is two bytes: the low one is the entry KIND and the high one is
    // a flag byte whose bit 0 means "a 48-byte block follows the name".
    uint16_t tag = 0;
    uint8_t  kind()  const { return (uint8_t)(tag & 0xFF); }
    uint8_t  flags() const { return (uint8_t)(tag >> 8); }
    float    scale = 0.f;      // "is parent compatible" in Invictus's own naming
    std::string name;
    std::string body;          // the text record
    uint32_t bodyOff = 0;      // where the record sits in the file -- a map
    uint32_t bodySize = 0;     // section's binary blocks follow it
    // The 48-byte instance block: a bounding box as centre + half-extents,
    // then 24 reserved bytes. Only present when flags() & 1.
    bool  hasBox = false;
    float boxCentre[3] = {0, 0, 0};
    float boxHalf[3]   = {0, 0, 0};
    bool isResource() const { return (tag & 0x400) != 0; }
    bool isInstance() const { return (tag & 0x100) != 0; }
    // "sourcefile x\y.dds" -> "x\y.dds", or empty when the record has none.
    std::string sourceFile() const;
    // any "key value..." line
    std::string value(const std::string& key) const;
};

struct RpkPack {
    std::string path;                                  // as opened
    uint32_t version = 0;
    std::vector<std::pair<int, std::string>> deps;     // slot -> filename
    std::vector<RpkEntry> entries;
    std::vector<unsigned char> raw;                    // the whole file
    const RpkEntry* byId(uint32_t id) const;
};

class ResourceDB {
public:
    // Load every .rpk under root. Returns packs loaded; errors are collected.
    size_t loadAll(const std::string& root);
    bool   loadPack(const std::string& path, std::string* err);

    size_t packCount() const { return packs_.size(); }
    size_t entryCount() const;
    const RpkPack* pack(const std::string& name) const;

    // Resolve a reference made FROM `from` with the pack-local id `rid`.
    // The high half indexes `from`'s dependency table; 0 and 0xFFFF mean
    // "this pack", which is the same convention readResID decodes.
    const RpkEntry* resolve(const RpkPack& from, uint32_t rid,
                            const RpkPack** inPack = nullptr) const;

    // Every entry whose TYPE is the entry (pack, id) - the resource tree the
    // engine walks with ResourceRef.getFirstChild / getNextChild. An entry's
    // `typeId` is its parent link, resolved through its own pack's dependency
    // table, so a child can live in any pack that depends on the parent's:
    // cars.rpk's `vehicle` (id 0x1000, kind 8) is GameLogic.VEHICLETYPE_ROOT
    // and each car's own pack contributes one vehicle type under it.
    struct Child {
        const RpkPack*  pack = nullptr;
        const RpkEntry* entry = nullptr;
    };
    std::vector<Child> childrenOf(const RpkPack& parentPack,
                                  uint32_t parentId) const;

    const std::vector<std::string>& errors() const { return errors_; }
    const std::vector<RpkPack>& packs() const { return packs_; }

private:
    std::vector<RpkPack> packs_;
    std::map<std::string, size_t> byName_;   // lowercased basename -> index
    std::vector<std::string> errors_;
};

ResourceDB& resourceDB();

// Find a file named by a record, matching components case-insensitively.
std::string resolveCaseInsensitive(const std::string& root, const std::string& rel);
// How many directories have actually been enumerated. The point of the cache
// is that this stays in the dozens rather than the tens of thousands.
size_t pathCacheDirScans();
size_t pathCacheLookups();
size_t pathCacheComponents();
// Only needed if something writes into the install while it is being read.
void clearPathCache();

// Resolve an asset path that may be STALE.
//
// A pack's `sourcefile` row records where the asset was when the pack was
// built, and in this install 147 of city.rpk's 149 rows no longer point at
// anything: the walls moved from maps\city\meshes\ to
// objects\meshes\walls\wallN\ and the rows were never repointed. The
// engine does not care, because it resolves through the pack dependency
// chain; a host that opens the stated path gets nothing and silently draws
// no building.
//
// So: try the stated path, and if it is not there fall back to the file's
// BASENAME, but only when exactly one file in the install carries it. An
// ambiguous basename is left unresolved rather than guessed - the same rule
// --fixpaths uses, and for the same reason: basename matching without it
// turns MW_Mod\Textures\Mask.png into a different file called mask.png.
//
// `recovered` counts how often the fallback fired, for reporting.
std::string resolveAssetLoose(const std::string& root, const std::string& rel,
                              size_t* recovered = nullptr);
size_t looseIndexSize();

} // namespace slrr
