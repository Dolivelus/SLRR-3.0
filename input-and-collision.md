# Input, the menu's coordinate frame, and driving into traffic

## The click now lands

Three things were between a tap and a button firing, and the first two were
each silent.

**`PhysicsRef.createBox` was a no-op** — registered twice, and the later
registration in `misc.cpp` returned nil. Every gadget gets one of these and
nothing else, so no button in the game had anything to hit. It now builds a
real box: parented to the Group, half-extents from the Style, `instantiated`
so `id()` answers its own handle.

**`String.token` searched for its delimiter set as a literal.** `token(n)`
passes `" \t\n"` — a set of characters, strtok-style — and the host searched
for those three as one sequence, which occurs in no real string. **Every call
returned token 0 whatever index it was asked for.** Silent: a null String
gives 0 from `intValue()`, 0 matches no object, the handler does nothing.
Every multi-token event parameter in the corpus went through it.

**The dispatch.** `gameCursorEvent` hit-tests the boxes, takes the topmost by
z (the toolkit's `pri`, divided by 1000, "higher overlaps lower"), breaks ties
on distance to centre because a menu's rows overlap, and calls `handleEvent`
on the box's parent — which is what Group's own comment says happens:
*"nem kell, a physicsinstanceok automatikusan kuldenek uzenetek a szulenek"*.

Verified rather than assumed: `--ui` asks each Group directly whether it can
find the box, and the answer is yes for all six. Host id and script id agree
on every one.

```
hit boxes: 6
   click (+0.000, +0.881)  video options   id 31 (script sees 31)  -> handler ran, findGadget found
   ...
clicked 6 of 6 boxes, 6 reached a handler
```

## Node space is not NDC, and Text never knew

`Osd.convertTextCoordinates` scales a UI coordinate before it becomes a node
position:

```java
new Vector3( x*SCALE_3D*vpAspect*vpWidth, -y*SCALE_3D*vpHeight, pri/1000.0 )
```

Rectangles go through it. **Labels do not** — `createText` hands a Text its
raw UI coordinate, because `Text.create` is a native and scaling is the
engine's job. The host's `Text.create` placed the node at `(x, -y)` with no
scaling at all, so with `SCALE_3D = 1.469` a menu's rows came out **0.176
apart for the boxes and 0.120 for the labels**. That is the half-row offset
the options menu has been drawing with since the UI first worked.

Fixed in `Text.create`, which now reads `SCALE_3D` off `java.render.Osd` and
the viewport figures off the Group's own Osd. The harness renderer needed the
same correction the other way: node coordinates were being used as clip
coordinates, so once they were properly scaled the header flew a third of a
screen off the left edge.

`Text.changeColor` was also still a stub in one of its two registrations, so
a button looked the same pressed, hovered and selected. The implementation in
`render.cpp` (which goes through `renderinst`) is the right one.

## A tap is an event, not a state

`Window` gained `notifyTap` / `takeTaps`, in window fractions with 0,0 at the
top left. Polling "is the button down" either misses a tap between two frames
or delivers the same one on every frame it spans, and a menu wants exactly one
click per press.

- **X11** — `ButtonRelease` on Button1, with `ButtonPressMask` added to the
  event selection.
- **Win32** — `WM_LBUTTONUP`, against the client rect.
- **Android** — a lift that was **never inside a driving zone**. The touch
  layout deliberately keeps the middle of the screen clear ("nothing in the
  middle where the car is"), so it is free for the menu and a thumb that was
  steering never produces one.

The release rather than the press in all three, so a drag that began elsewhere
does not count — the same rule the toolkit's own LCLICK uses.

`gameCursorTap` converts a window fraction into node space, which is the flip
and scale `convertTextCoordinates` applies, and the play loop drains the taps
each frame. With no gadget under the finger the hit test finds nothing and the
tap costs a comparison per box.

```
tap 0.5 0.20 -> a gadget took it        the first menu row
tap 0.5 0.70 -> nothing there           empty space below the menu
tap 0.1 0.92 -> a gadget took it        the DEBUG button, bottom left
```

## You can no longer drive through traffic

Forty to sixty cars were simulated, placed, drawn — and nothing ever asked
whether the player was inside one. The play loop collided the player against
the single rival and against walls, and that was all.

A traffic car is **on rails**: it has a position, a heading and a speed along
its path, and no way to be pushed sideways or spun without a dynamic model it
does not have. So `collideTraffic` collides it as a real box with real mass
through the same separating-axis test and impulse solver the car-to-car case
uses, and then keeps only the part of the response it can express — the change
in speed along its own heading. The rest is absorbed by the lane.

That is much closer to the truth than either alternative: an immovable bollard
that launches the player off it, or nothing at all.

```
a traffic car is on rails:
  contact                                              ok
  the player is slowed                                 ok
  the traffic car is shoved along its lane             ok
  and it is not pushed into reverse                    ok
  a glancing blow is a contact                         ok
  the player loses that sideways speed                 ok
  the traffic car keeps its lane speed within reason   ok
  traffic eight metres below is not hit                ok
```

The vertical test matters in this city: a flyover over a street would
otherwise be a head-on.

## Still open

- **Nothing shows a menu during play.** The click path, the tap plumbing and
  the coordinate frame are all in place and exercised by `--ui`; what is
  missing is the game putting an Osd up over the drive loop.
- **`CarShape` is a constant** (2.1 x 0.85, and 2.2 x 0.9 for traffic) rather
  than each car's own footprint, which the assembled bounds already give.
- **Pedestrians are not collided with at all.**
- **No damage.** `damage` and `intdamage` sit on every part cfg and
  `slotdmgmode` on every hub slot, and nothing reads them. That is the whole
  point of SLRR and it is the next large piece.
