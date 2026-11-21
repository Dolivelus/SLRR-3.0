// A racing line.
//
// `.spl` is plain text, one node per line, whitespace separated:
//
//   x y z   dx dy dz   corridor   c8   flagA  [vEnd vStart flagB]
//
// Decoded from the two shipped files (maps/ROC_track/race.spl, 52 nodes, and
// cars/racers/ROC_cars/ROC_*.spl, 57 nodes each - the same 4.12 km loop):
//
//   x y z        the node, world space.
//   dx dy dz     a UNIT tangent, the direction of travel at the node. It is
//                not the segment direction: on every node tested it sits
//                between the incoming and outgoing segment directions, which
//                is what a tangent does and a chord does not.
//   corridor     metres. 10 on the long straights, 2.5 through the tight
//                climbing esses, so it is how far off the line the driver
//                may wander, not a track width.
//   c8           UNDECODED. 100.00 on 33 of 57 GT3 nodes and 1.35/1.60/1.90/
//                2.60/100 on the map spline. Tested against geometric corner
//                radius, segment length, traversal time, the speed columns
//                and a lateral-acceleration limit; none of them fit across
//                the whole file, so it is carried through and not used.
//   flagA/flagB  0/1.
//
// The last three columns exist only on the CAR splines, and they are the
// speed profile. They chain: each node's vStart is the previous node's
// vEnd - rows 4..9 of ROC_GT3 read (200->150), (150->120), (120->120),
// (120->135), (135->145), (145->145), which is braking into a corner, a
// held minimum, and power back on. 10000 means no limit. The unit is km/h:
// at node 13 the line turns on a 70 m radius at 95 km/h, which is 1.0 g,
// and the same check across the constrained nodes stays between 1.0 and
// 1.4 g. So a map `.spl` is the route and a car `.spl` is a lap driven on
// it, which is exactly how java.game.Roc uses them - the round picks a car
// name and the spline is that name plus ".spl".
#pragma once
#include <array>
#include <string>
#include <vector>

namespace slrr {

struct SplineNode {
    float pos[3] = {0, 0, 0};
    float tan[3] = {0, 0, 1};
    float corridor = 10.f;
    float c8 = 100.f;          // carried, not used
    int   flagA = 0, flagB = 0;
    float vEnd = -1.f;         // m/s, <0 = no limit / absent
    float vStart = -1.f;       // m/s, <0 = no limit / absent
    float arc = 0.f;           // metres from node 0 along the CURVE
};

// The line resampled at a couple of metres. The nodes alone are not the
// line: ROC_GT3 puts 349 m between two of its nodes, and the chord between
// them is 30 degrees away from the tangents the file states at either end.
// That is what the tangents are FOR - the segment is a cubic Hermite, and
// treating it as a straight line sends a driver off at every fast sweeper
// because the route it is given has no corner in it at all.
struct SplinePoint {
    float pos[3] = {0, 0, 0};
    float tan[3] = {0, 0, 1};
    float arc = 0.f;
    float curvature = 0.f;     // 1/m, signed, +ve turning left
    float corridor = 10.f;
    float speed = -1.f;        // m/s, <0 = no limit
    int   node = 0;
};

struct Spline {
    std::string path;
    std::vector<SplineNode>  nodes;
    std::vector<SplinePoint> pts;
    float length = 0.f;        // closed-loop length along the curve
    float step = 2.f;          // resample spacing
    bool  hasSpeeds = false;
    // A race line is a lap and wraps; a ROUTE through the city is a line
    // from here to there and stops. Everything that walks the arc has to
    // know which it is holding, or a bot that reaches the finish turns
    // round and drives the route backwards.
    bool  closed = true;

    bool load(const std::string& file, std::string* err);
    // Build from a plain polyline - a route out of the road network, which
    // carries no tangents of its own, so they come from the chords either
    // side of each point. `corridor` is how far off it the driver may go.
    bool build(const std::vector<std::array<float,3>>& pts, float corridor);

    // Index of the resampled point at or before an arc length (wrapping).
    int  indexAt(float s) const;
    // Position and unit tangent at an arc length.
    void sample(float s, float pos[3], float tan[3]) const;
    // Arc length of the closest point on the curve to p, and the signed
    // lateral offset (+ve to the left of the direction of travel).
    //
    // `hint` is where the caller last was. It matters: the ROC track runs
    // back alongside itself, and a global search hands a driver at 2324 m
    // the point at 3156 m because it is twenty metres closer in space. The
    // search stays within `window` metres of the hint and only falls back
    // to the whole line when nothing there is within 60 m, which is a car
    // that has genuinely left the track rather than one passing a
    // neighbouring straight.
    float project(const float p[3], float* lateral,
                  float hint = -1.f, float window = 150.f) const;
    // Speed limit at an arc length; <0 when the file carries none.
    float speedAt(float s) const;
    float curvatureAt(float s) const;
    float corridorAt(float s) const;

private:
    void  resample();
};

} // namespace slrr
