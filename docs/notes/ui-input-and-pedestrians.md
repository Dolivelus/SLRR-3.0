# Wiring the UI to the game, and letting pedestrians out of their cell

Two things the host could build but not operate: a menu nothing could click,
and pedestrians pinned to the polygon they spawned in.

## The click path, end to end

SLRR's toolkit does not poll a cursor. Every gadget carries a one-millimetre
box and the engine delivers the hit to the box's **parent**. `Group.activate`
says so outright:

```java
setEventMask( EVENT_CURSOR );
//Input.cursor.addHandler( this ); ez nem kell, a physicsinstanceok
//                                 automatikusan kuldenek uzenetek a szulonek!
```

*"not needed - the physics instances send the messages to the PARENT by
themselves."* So the chain is:

```
createButton  phy.createBox( g, sty.rWidth, sty.rHeight, 0.001, string )
              phy.setMatrix( pos, null )
              g.gadget.addElement( btn )
engine        hit-test the boxes, EVENT_CURSOR to the parent node's instance
Group.handleEvent   ec = param.token(0)
                    physicsId = param.token(3)   (LDOWN, LUP, HOVER, LEAVE)
                    physicsId = param.token(2)   (LCLICK)
                    findGadget(physicsId) -> press / release / click
Gadget.sendMessage  handler.osdCommand( cmd )
```

Three things were missing.

### `PhysicsRef.createBox` was a no-op

Registered twice, and the later one - in `misc.cpp` - returned nil. So no
gadget ever had anything to hit, which is exactly what "it boots but there is
no input method" looks like from outside. It now builds a real box: parented
to the Group, sized from the Style (`volSize` is a half extent),
`instantiated` so `id()` answers the box's own handle, and registered in a
flat list the cursor walks.

`PhysicsRef` also stopped carrying a payload of its own. It extends
`ResourceRef` and `Gadget` calls `g.phy.id()` constantly, so a separate
`PhysState` was a second payload on a handle whose other half was already a
`NodeState`.

### `String.token` searched for its delimiter set as a literal

This is the one worth keeping in mind, because it is not a UI bug.

```java
public String token( int n ){ return token( n, " \t\n" ); }
```

The second argument is a **set of delimiter characters**, strtok-style. The
host searched the subject for those three characters as one literal sequence,
which occurs in no real string, so **every call returned token 0 whatever
index it was asked for**. It fails silently: a null String gives 0 from
`intValue()`, 0 matches no object, and the handler quietly does nothing. Every
multi-token event parameter in the corpus went through this. Fixed to split on
any of the characters, with runs collapsed so a double space does not shift
every index after it.

### The dispatch

`gameCursorEvent(vm, x, y, ec)` hit-tests the boxes, picks the topmost by z
(the toolkit's `pri`, divided by 1000 into z, "higher overlaps lower"), breaks
ties on distance to centre because a menu's rows overlap, then resolves
`handleEvent` on the parent and calls it. `gameCursorClick` sends LDOWN, LUP
and LCLICK, which is what a tap is.

The param string carries the box id in **both** token 2 and token 3, so that
every reader in `Group.handleEvent` finds it where it looks. That shape is
fitted to the readers, not recovered from the engine, and is the one guess in
this path.

`--ui` now reports it:

```
hit boxes: 6
   click (+0.000, +0.881)  video options    id 31 (script sees 31)  -> the group's handler ran
   ...
clicked 6 of 6 boxes, 6 reached a handler
```

Host id and script id agree on every box, all six dispatch into
`java.render.Group.handleEvent`, and a gadget is observably found, pressed and
released - `Text.changeColor` fires with `COLOR_PRESSED` then `COLOR_SELECTED`.

**Not finished.** Only one of the six reaches `press()`; the other five enter
`handleEvent` and `findGadget` does not match, even though the ids agree and
all six boxes share one parent Group. That is the next thing to chase, and it
is a focused one - the whole path around it is proven.

**Also still to do:** nothing yet turns a real tap or mouse click into
`gameCursorClick`. The hit test takes node-space coordinates; the platform
backends need to convert a pointer position and call it. Android's touch zones
already map to driving scan codes and are untouched by this.

## Pedestrians now use the whole pavement

They were pinned to their spawn polygon, and correctly so: the walk mesh's own
per-edge link field is undecoded - the values are in range and look like cell
ids, but following them is one-way almost everywhere and throws a pedestrian
hundreds of metres across the map.

None of that matters for walking. **Two cells are neighbours when they share
an edge**, the polygons are already in world space, and that is a property of
the geometry rather than of the format. `WalkNet::buildAdjacency` keys each
edge on its two endpoints rounded to the centimetre in canonical order, so the
same seam hashes the same from either side, and pairs them up. A third cell
claiming an edge is ignored: a walk surface is a manifold, and a triple edge is
bad data rather than a junction.

```
walk mesh : 950 leaf cells, 3523 edges, 1623 portals (202 reach a decoded cell)
adjacency : 276 of 3523 edges border another cell (8%), from shared geometry
portals taken      : 3402
off-mesh pedestrian-steps: 0
```

3,402 crossings in sixty seconds and still **not one step off the walkable
polygons** - which is the proof the adjacency is right, because a wrong link
would put somebody in a wall immediately.

The other 92% of edges are genuine boundaries. A probe that steps out through
an unmatched edge and asks which cell it landed in was tried and found nothing
at any step from 0.3 m to 8 m, so those cells do not merely fail to share
vertices - they do not abut at all. Bridging them would be inventing ground,
and it is left undone until something in the data says where a crossing
belongs. That is what a pedestrian crossing a road needs, and it is the next
piece of this.

## Where traffic and pedestrians already are

Both are in the playable scene, not only in their harnesses:

```
--play drive peds 300 traffic 60
   traffic: 60 cars within 400 m (taxi, wagon, Civilvan, coach, erbilac), 112152 triangles
   pedestrians: 300 on 950 cells, 6 models, 325500 triangles (nearest 13 m)
   60 frames, 93.7 ms average
```

325,500 triangles for 300 pedestrians is the number to attack before this runs
on a phone: a thousand triangles each, at every distance, with no LOD and no
culling beyond the radius. The traffic fleet is a third of that for 60 cars.
