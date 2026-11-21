// Skeletons and skeletal animation: the .skl a render object names with its
// `skeleton` row and the .matrixdata an animation resource (kind 19) names
// with `sourcefile`.
//
// .skl (and the identical .bon) is text, nine lines per bone:
//   name
//   parent index (-1 for the root)
//   three lines: the 3x3 rotation, row by row (row-vector convention: the
//                rows are the bone's axes in its parent's frame)
//   the translation from the parent, in centimetres
//   three lines of joint limits (min, max radians per axis; unused here)
// The pose it records is the bind pose the skinned mesh was exported in -
// the animation's first key, exactly.
//
// .matrixdata is binary, little-endian:
//   u32 bones
//   per bone: u32 keys, then keys x 8 floats
//             (time s, quaternion x y z w, unit direction of the offset x y z)
//   the bone names, '\n'-separated, in the same order
// The quaternion is the bone's rotation relative to its parent (its matrix
// is the transpose of the .skl rows); the offset is the direction times the
// .skl translation's length. Keys are 0.1 s apart and the clip loops.
//
// SCX skinned vertices index the mesh's bone palette with bone[4]; the
// palette holds skeleton bone indices. Positions are in metres, y up, the
// same space as the skeleton (whose translations are centimetres).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

// A rigid transform in the row-vector convention: p' = p * R + t.
struct Xf {
    float r[9] = {1,0,0, 0,1,0, 0,0,1};
    float t[3] = {0,0,0};
};
Xf   xfMul(const Xf& a, const Xf& b);           // a then b
Xf   xfInverse(const Xf& a);
void xfPoint(const Xf& a, const float in[3], float out[3]);
void xfVector(const Xf& a, const float in[3], float out[3]);

struct Bone {
    std::string name;
    int   parent = -1;
    Xf    local;                     // the bind pose relative to the parent (metres)
    float length = 0.f;              // |translation| in metres
};

struct Skeleton {
    std::vector<Bone> bones;
    std::vector<int>  order;         // parents before children
    std::vector<Xf>   bindWorld, bindInverse;
    int find(const std::string& name) const;     // case-insensitive, -1 if none
};

struct AnimTrack {
    std::vector<float> keys;         // 8 floats per key
    size_t count() const { return keys.size() / 8; }
};

struct AnimClip {
    std::vector<AnimTrack>   tracks;
    std::vector<std::string> names;
    float duration = 0.f;            // the loop length: last key + one step
};

bool loadSkeleton(const std::string& path, Skeleton& out, std::string* err = nullptr);
bool loadAnimClip(const std::string& path, AnimClip& out, std::string* err = nullptr);

// Loaded once per path and kept; nullptr when the file does not load.
const Skeleton* skeletonCached(const std::string& path);
const AnimClip* animClipCached(const std::string& path);

// A clip bound to a skeleton: which track drives which bone.
struct Rig {
    const Skeleton* skel = nullptr;
    const AnimClip* clip = nullptr;
    std::vector<int> trackOf;        // per bone, -1: held at the bind pose
    float naturalSpeed = 0.f;        // m/s the walk covers at speed 1, 0 if not a walk
    bool bind(const Skeleton* s, const AnimClip* c);
    // The skin matrices at time t (looping): bindInverse * animatedWorld.
    void pose(float t, std::vector<Xf>& skin) const;
    // The animated world transforms at time t.
    void world(float t, std::vector<Xf>& out) const;
};

// Blend a vertex by up to four weights. `palette` maps the vertex's bone
// slots to skeleton bones.
void skinVertex(const std::vector<Xf>& skin, const std::vector<uint32_t>& palette,
                const uint8_t bone[4], const float weight[4],
                const float pos[3], const float nrm[3], float outPos[3], float outNrm[3]);

} // namespace slrr
