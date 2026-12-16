// The city's props drawn by the host (docs/city-renderer-plan.md).
//
// The engine walks the map's whole placement tree every frame - in Valo City
// some 50,000 nodes - to find the 2,000 things it draws, and that walk is most
// of a frame at the player's settings. Here the same placements are read from
// the map packs with the host's own readers (map.cpp, objlib.cpp, scx.cpp),
// kept as instances of shared meshes, culled through a grid with the engine's
// own detail formula and drawn instanced on the GL thread, inside the engine's
// frame, with its camera, fog and sun. The engine's walk skips the map's
// placement trees once their pack is ready (SLRR_CITY=1).
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace cityprops {

bool enabled();                                   // SLRR_CITY=1
// SLRR_CITY_OVERLAY=1 (with SLRR_CITY=1): the engine keeps drawing its props
// and the host's are drawn over them tinted red, to compare the two
bool overlay();
// a part of the pack's props stands at p (within tol metres, at least 5 cm)
bool drawsAt(const std::string& pack, const float p[3], float tol = 0.05f);
// the host draws the placement whose scene node has this id: 1 yes, 2 by day (a street lamp),
// 0 no, 3 no and it holds no placement, -1 not ready
int drawsNode(const std::string& pack, uint32_t id);
// the engine skips that node from now on: the host draws its placements
void handedOver(const std::string& pack, uint32_t id);
// it is day in the last frame the props were drawn (unknown counts as night)
bool day();
// (diagnostics) the host part nearest to p, and how far it is; -1 if the pack is not ready
float nearest(const std::string& pack, const float p[3], float out[3]);

// (the engine's thread) the walk met the placement tree of this map pack
// ("maps\city2.rpk"): read it in the background. True once it can be drawn
// here, so the engine may skip that tree.
bool want(const std::string& root, const std::string& pack);

// What a frame's camera gives the drawing: the engine's detail formula
// (Renderer::updateDetail, 0x513CC0) and its cut, read on the engine's thread.
struct Detail {
    float eye[3] = {0, 0, 0};
    float scale = 1.f;      // s1 * s2 / k: detail = radius * scale / distance
    float base = 0.f, maxDetail = 1.f, nearSq = 0.f, cut = 0.01f;
};

// The scene as the engine last drew it (d3d9gl tracks it from the draws).
struct Look {
    float view[16], proj[16];
    int vp[4] = {0, 0, 0, 0};          // the GL viewport and depth range the camera drew with
    float depth[2] = {0, 1};
    float fix[2] = {0, 0};
    bool  fog = false;
    float fogColour[3] = {0, 0, 0}, fogStart = 0, fogEnd = 1;
    float sunDir[3] = {0, -1, 0}, sunColour[3] = {1, 1, 1}, ambient[3] = {0.3f, 0.3f, 0.3f};
    float alphaRef = 0.5f;   // the engine's alpha test reference, as its last alpha-tested draw set it
};

// (the GL thread) draw what is ready. Leaves GL state changed: the caller
// forgets its cache afterwards.
void glDraw(const Look& look, const Detail& det);

// SLRR_CITY_NEAR=FRAME,R: the host's instances within R of the eye, in plan
// (scene.cpp prints the engine's placements there in the same frame)
void dumpNear(const float eye[3], float R);

} // namespace cityprops
} // namespace slrr
