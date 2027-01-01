// The ground as triangles, for the tyres (src/tyre_model.cpp tyre_contact).
//
// The engine's own ray (0x49E3D0) walks the whole scene for every ray, 1-5 ms each. The triangles it
// tests are already in the world frame: a scene node of type 1 has a collision payload
// (ResHandle_getPayload 0x419860) with its vertices at +0x14 (float3), its triangle count at +0x18
// and its triangles at +0x1C (0x20 each: +4/+8/+0xC vertex indices, +0x10 the face normal). So the
// triangles around the player are copied out once in a while into a grid here, and the tyres cast
// their rays against that: a few microseconds for dozens of rays.
#pragma once
#include <cstdint>

namespace slrr { namespace x86 { struct M; } }

namespace slrr {
namespace ground {

// the scene's world node (from a camera's node, up its type-1 parents); 0 if there is none yet
uint32_t worldNode(x86::M& m);
// copy the triangles within radius of centre (metres) out of the scene, if the last copy is older
// than maxAge simulated steps or was made more than a third of the radius away; true when there are some
bool refresh(x86::M& m, const float centre[3], float radius, uint64_t step, uint64_t maxAge);
// the first triangle along a segment (from a, along the unit direction d, up to len): its distance,
// and the face normal turned against d
bool ray(const float a[3], const float d[3], float len, float& t, float n[3]);
// counters for a log line
void stats(unsigned& tris, unsigned& meshes, double& ms);

}  // namespace ground
}  // namespace slrr
