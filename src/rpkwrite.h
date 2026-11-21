// Writing .rpk packs back out.
//
// Reading a format is a claim; writing it and having the reader agree is a
// test of that claim. It is also what a rework needs: this install ships 715
// resource records whose `sourcefile` names a file that is not there, and
// 117 of those are pure path drift -- the file exists under the same name in
// a different directory. All 14 of cars.rpk's are the on-screen display,
// moved from `cars\osd\...` to `cars\...` and never repointed, which is why
// this build has no OSD.
//
// Two shapes of pack, and they need different treatment:
//
//   * Ordinary packs (cars, parts, frontend, objects) are a header, an entry
//     table, then a body blob that is 100% covered by the entries and ends
//     exactly at EOF. Those can be rebuilt freely -- bodies may change length
//     and every offset is recomputed.
//
//   * Map packs interleave bodies with POLY and PHYS blocks; in city.rpk the
//     bodies are 0.2% of the span they cover. Nothing may move there, so a
//     body may only be replaced by one of the SAME length, padded with
//     trailing newlines if the new text is shorter.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

struct RpkPack;

// True when every byte between the first and last body belongs to a body,
// and the last one ends at EOF -- the rebuildable shape.
bool packIsContiguous(const RpkPack& pk);

// Writes `pk` to outPath, taking each entry's body from `bodies` (which must
// have one entry per pack entry). Chooses a full rebuild or an in-place
// patch by the shape above; an in-place patch fails if a body grew.
bool writePack(const RpkPack& pk, const std::vector<std::string>& bodies,
               const std::string& outPath, std::string* err);

} // namespace slrr
