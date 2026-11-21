# Road network and pavements: `city.trc` and `city.walk` decoded

Companion to `claude/map-format.md` and `claude/traffic-and-the-demo.md`.
Neither file is in the packs — both are loose, in `maps/city/ai/`, and
**only `city` has an `ai` directory**, which is also why `getNearestCross`
returns null on every other map: there is nothing there.

```
city.trc    843 KB  the traffic network   lane records + node records
city.walk   990 KB  the walkable mesh     1,799 cells
city.rest    55 KB  rest or parking spots
```

## `city.trc` — the roads

```
lane records   : 10737  (612009 of 843301 bytes, 72.6% of the file)
chained paths  : 5430, 375169 m of road in total
junctions      : 2612
bounds         : x -1425.2..1372.2  y -2.1..19.2  z -1808.0..1542.2
```

### The lane record

```
14 f32   endpoint A (3), endpoint B (3), the tangent at A (3), the tangent
         at B (3), then the tangent's LENGTH, twice
u8       0x01 terminator
```

57 bytes. The doubled length is what makes the record findable:
`f12 == f13 == |f6..f8|` is not something a random window satisfies, and with
endpoint sanity checks it gives 10,737 hits covering 72.6% of the file.

**A lane is a cubic Hermite curve** from A to B with those two tangents
(derivatives over t = 0..1, so about as long as the lane). On a straight lane
the two are equal and point along B - A; on a junction connector they do not:
record 121882 leaves A heading west (-18.8, 0, 2.9) and arrives at B heading
south (5.7, 0, 18.1). 5,042 of the 10,737 lanes bend by more than 15 cm.
Drawn as chords A-B, every connector cut its corner across the pavement, and
the bots following them drove into the kerbside trees; the host now
tessellates bent lanes every 2.5 m (`GroundNet::loadTrc`).

**A path is a LANE, not a road.** Measuring every path's distance to its
nearest neighbour settles it — everything has one within a few metres, and
roads would be ten to twenty apart. That one fact decides the whole driving
model; `claude/traffic-and-the-demo.md` has what follows from it.

### The node records are not fully parsed

The other 27% is node records in more than one shape. The understood one
parses 271 nodes cleanly, then hits a record starting with three plain u32s
instead of a link count. This does not block the network: lanes are
self-delimiting, so the geometry comes out whole, and junctions are recovered
as endpoints shared by three or more lane ends — which is what a junction is.

## `city.walk` — the pavements, decoded

Each of the 1,799 lines is

```
x1,y1,z1,x2,y2,z2 <id>;<blob>
```

a bounding box, a cell id (1..1799, unique), and a blob written with the
letters **A–P**. Each PAIR of letters is one byte, **first letter the high
nibble**, and the bytes are a little-endian **u32 stream**. Every one of the
1,799 blobs decodes 4-byte aligned with `u32[0]` equal to the remaining byte
count — which is what confirms the encoding rather than assuming it.

A record is

```
u32      byte count
f32[5]   origin x, origin z, then three more (a plane, by their size)
         then edge records, each:
u32          the neighbouring cell's id, or 0xFFFFFFFF for none
u32          21 when that field holds an id, 22 when it is 0xFFFFFFFF
f32[4]       x1 z1 x2 z2
```

**Each cell is a polygon.** Cell 1's four edges are P1→P2, P3→P1, P4→P3,
P2→P4 — a quadrilateral. They are **not stored in loop order**, so they have
to be chained end-to-start; taking the start points as written gives a
bow-tie.

Coordinates are relative to the record's own origin, and a cell whose origin
is `(0,0)` therefore states its polygon in **world** space. That is how the
big records work: they are BVH nodes over the small ones, they carry a
further section tagged **23** (undecoded, presumably the child list), and
their geometry is world-space while a leaf's is local.

### What the decode is worth

```
leaf cells decoded            929   (boxes under 40 m)
polygon inside its own box    929
centroid inside its polygon   929
pavement area                 29,404 m^2
box heights                   5.5 m on 976 of 1,799 cells
```

Both checks pass for **every** decoded cell, which is the evidence that the
coordinate frame and the chaining are right.

### What is still wrong: the tag-21 field is not a neighbour

The u32 before a tag-21 edge looks like a cell id and is in range for 1,664
of 1,698 edges — but it is not the neighbour:

- the links come out **one-way** almost everywhere (1,662 asymmetric, 2
  symmetric);
- converting both cells' shared edge to world space, **none** of the 1,658
  testable pairs match;
- following them moves a pedestrian hundreds of metres across the map rather
  than through the shared edge.

So pedestrians stay in the polygon they were placed in, which is verified
ground, and portal crossing sits behind `SLRR_PED_PORTALS=1` until the field
is understood. The likely answer is in the undecoded tag-23 section of the
BVH nodes.

## Pedestrians

`java.game.Valocity.enter` registers six types with `addPedestrianType` and
then calls `setPedestrianDensity(0.003)`. Like `addTraffic`, that is a script
wrapper: it multiplies by `Config.pedestrianDensity` and forwards to the
native `setPedestrianDensityN`.

**The density is people per square metre**, not per cell. 0.0003/m² over the
29,404 m² decoded gives 8 — reading it as people-per-cell gives three people
in the whole of Valo City. The figure will rise with the mid-size cells once
the BVH is walked.

`--peds [file.walk] [peds N] [steps N] [dt S]` walks them and fails if any
leaves its polygon:

```
929 leaf cells, 3439 edges, 1581 portals (202 reach a decoded cell)
400 pedestrians, 60 s: 32,255 m walked, 0 off the mesh
```

Not every cell is convex, so a point between the centroid and a vertex is not
guaranteed to be inside — about a fifth of the walkers were leaving through a
reflex corner until targets were tested rather than assumed.

## In the host

`GroundNet::loadTrc` scans for lanes and chains them; `WalkNet::load` decodes
the walk cells. `--roads <file.trc>` runs the arc-length and crossing queries:

```
arc-length probes: 82
   route length >= straight-line distance: 82 of 82 (ratio 1.00000 .. 1.01240)
nearest crossing : found for 1086 of 1086 path starts, mean distance 1.00 m
```

In `--game` every `GroundRef` native first loads the `.trc` and `.walk` of
its own map (`groundEnsureNetworkFor`); without it `getNearestCross` returned
null and the script loops in `RaceSetup.enter` and `Valocity.enter` spun for
ever (DEMO and QUICKRACE froze). Routes are resampled to 4 m for the bots.

## Remaining

- the `.trc`'s second node encoding
- `city.walk`'s tag-23 section — the BVH children, and almost certainly where
  the real cell adjacency lives
- `city.rest` — `x1,y1,z1,x2,y2,z2 <index>;<a>,<b>`, boxes with a small index
  pair; rest or parking spots
- `.pyx` (one file, nothing references it)

Host: `src/ground.cpp`, `src/ped.cpp`, `--roads`, `--peds`.
