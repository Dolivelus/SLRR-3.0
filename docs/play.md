# Playing it

`--play` is the host's own game: the city it already knew how to photograph,
drawn thirty times a second from behind a car, with the keyboard driving.
Nothing new was added to the engine to get there — the rasteriser, the car
assembly, the vehicle model, the road network, the bot brain and the quick-race
script path were all already working. What was missing was a window, a clock,
and enough culling to make a frame affordable.

```
./slrr_vm <install-dir> --play [drive|quickrace|demo] [options]
```

| mode | what it is |
|---|---|
| `drive` (default) | free driving. A car on the nearest road, no race. |
| `quickrace` | the menu's own `CMD_QUICKRACE` path: the script picks the race, builds both cars, parks them on the grid, and you race the bot to the line. |
| `demo` | attract mode — the same race with nobody driving; both cars are on brains and the camera rides the first one. |

Options, all optional:

| | |
|---|---|
| `size W H` | window size. The rasteriser is software, so this is the main performance dial. Default 640x360. |
| `car <name>` | substring of the car to drive in `drive` mode. Without it, the first car in a racer pack that assembles into a real car. |
| `far <m>` | how far the culling grid reaches. Default 220. |
| `detail <px>` | smallest triangle worth drawing, in pixels. Default 1.6; raise it for speed. |
| `carparts` | keep the engine bay in the car (see below). |
| `objpx <px>` | smallest object worth drawing. Default 5. |
| `threads <n>` | cores to rasterise on. Defaults to what the machine has. |
| `nowalls` | turn world collision off. |
| `clipfar <m>` | override the far plane, apart from the cull distance. |
| `time <h>` / `night` / `dusk` | the look. Defaults to night, which is the clock quick race sets anyway. |
| `frames N` | stop after N frames. |
| `record <dir>` | write every frame as a PNG. Works with no display at all. |
| `traffic N`, `peds N` | the rest of `--view`'s options still apply. |

## Controls

| | |
|---|---|
| arrows | throttle, brake, steer — read from `save/controls/active_control_set`, so your own bindings apply |
| space | handbrake |
| A / Z | shift up / down — whatever the shipped control set binds, which is A and Z. It also shifts for itself. |
| C | cycle camera: chase, bumper, far chase |
| R | put the car back on the road |
| Esc | quit |

## Building

```
cmake -S . -B build && cmake --build build -j
```

X11 is the only new dependency and it is optional — `libx11-dev` on Debian or
Ubuntu, `libX11-devel` on Fedora. CMake says which way it went:

```
-- X11 found: --play can open a window
```

Without it the build still works and `--play` records frames instead of
showing them, which is also what happens on a machine with no `DISPLAY`. So
a headless box can still produce a video:

```
./slrr_vm <install> --play quickrace size 480 270 frames 1800 record frames/
ffmpeg -framerate 60 -i frames/f%05d.png -pix_fmt yuv420p race.mp4
```

There is no Windows backend yet. The window layer is one small file
(`src/window.cpp`) behind a four-method interface, so a Win32 version is a
contained job; everything above it is already portable.

## What a race looks like

```
--- play: quickrace ---
   culling grid: 1521722 triangles bucketed in 0.1 s
   setting the race up from the game's own script...
   Ishima_Enula_WRY  vs  MC_GTB
   525 m to the finish at (-108, -504)
   the car is 27963 triangles in 13 batches
   frame    0   230.5 ms   79369 tris submitted,  71394 drawn       1 km/h  gear 1     900 rpm
   frame  300    72.2 ms   89423 tris submitted,  47644 drawn     125 km/h  gear 4    6047 rpm
   frame  600    69.8 ms   92815 tris submitted,  51618 drawn     187 km/h  gear 6    5264 rpm
   >>> YOU cross the line at 13.7 s
   >>> the rival crosses the line at 19.6 s
   *** YOU WIN by 5.88 s ***
```

Everything above the frame counter is the shipped script's own work — the
same `CMD_QUICKRACE` path the headless `--quickrace` harness runs, stopped
one step earlier and handed to a real-time loop instead of being raced on
paper.

## Picking a car to free-drive

`findCars` lists everything the packs call a vehicle, and plenty of those are
not cars: the first entry is "Weight", and "badge" assembles perfectly well
into a 1,392-triangle stub with four wheels, a chassis and sixteen paint
colours. So `drive` takes the first entry from a racer pack that assembles
into something with at least twelve parts.

## What made a frame affordable

The single-frame path submits the whole city every time — 1,522,072 triangles
for one still, of which 325k survive clipping. That is fine for a PNG and
hopeless at thirty frames a second. Four things were in the way, and only one
of them was the city:

**1. The city, which was the easy part.** Each batch gets a uniform XZ grid
over its triangles, built once (0.1 s for all 1.5M), so a frame asks "which
cells are near and in front" instead of transforming everything. The first
frustum test used a flat cosine of −0.35 — a 110° half-angle, so it kept two
thirds of the city; the real test is the half-angle of the view's *diagonal*,
about 50° at 16:9.

**2. The skydome was being read off disk every frame.** `loadScx` on
`skydome.SCX` plus `loadTexture` and `buildMipChain` on the sky, per frame,
for a 350-triangle mesh: 120 ms of a 250 ms frame, and completely invisible
because the result looked exactly right. The env map and the lens-flare atlas
were doing the same. They load once now.

**3. The dome was also outside the far plane.** It is scaled to the map's
span — 6,517 m — and `--play` pulls the far plane in to a few hundred metres,
so every one of its triangles was clipped away at full price. A sky has no
real distance, so it now moves in with the far plane.

**4. The car was 93,444 triangles — 73% of the frame.** A shipped SLRR car is
assembled whole, engine bay and all. The part cfg's own `category` says which
is which (1 mechanical, 2 body panel, 3 wheel), and the mechanicals sit inside
the shell where a chase camera cannot see them. Dropping category 1 halves the
car. `carparts` puts it back.

Most of what remains in range at any moment is sub-pixel detail — 132,544
triangles drawn into a 480x270 frame is one triangle per pixel, and they cost
the same to set up whatever they cover — so the grid also stores each
triangle's size and drops the ones that would land on less than `detail`
pixels.

Together: 250 ms a frame down to about 75 ms at 480x270 on two throttled
cores, with the city at 220 m. On an ordinary desktop it is comfortably
playable; the remaining cost is triangle setup, so resolution matters less
than `far` and `detail`.

## The rasteriser runs on every core

`drawTriangles` was one loop doing two jobs with different shapes. Setup —
transform, light the corners, clip, project, pick a mip — is per triangle and
touches nothing shared. The fill writes colour and depth. So the function is
split at that seam (`ReadyTri`), and `drawBatches` runs the two halves
differently:

* **Setup splits by batch**, with threads taking the next free one. Handing
  each thread a fixed slice left most of them idle: the batches are wildly
  uneven, one terrain sheet against a few hundred small object batches. Each
  thread writes into that batch's own output, so the submission order
  survives — which is what the blended pass depends on.
* **The fill splits by horizontal band**, four bands per thread, taken
  dynamically. Bands are disjoint rows, so no two threads touch the same
  pixel or depth slot and no lock is needed; the sky half of a frame costs
  nothing like the street half, hence more bands than threads.

The still-image path (`--view`, `--carview`, …) still calls `drawTriangles`,
which is now setup-into-a-scratch plus one full-frame fill, and renders
byte-for-byte what it did before. One and two threads produce identical
frames.

On the two throttled cores this was developed on that is about 1.5× on the
whole frame and 1.55× on the batch stage. The design is what scales: on a
machine with eight, both stages have work to hand out.

## Culling by object, then by triangle

Batches are merged by material across the whole city, so object identity used
to be lost and a distant building could only be rejected one triangle at a
time. Each batch now records which triangles came from which **placement**,
with a bounding sphere: 20,669 placements across 163 batches. One sphere test
throws away the lot.

Object culling alone turned out to be a *regression* — it put more work
through the rasteriser than the per-triangle size test it replaced, because
a building that survives still has hundreds of triangles that land on less
than a pixel. Both tests, in that order, is the arrangement that wins, and
the triangle test is now better informed than it was: it knows the object's
own distance where the grid only knew the nearest corner of a 48 m cell.
`objpx` sets the smallest object worth drawing (default 5 px), `detail` the
smallest triangle (1.6 px).

The terrain has no placements — it is one undivided sheet — so it still goes
through the uniform grid.

### The slab of blue stripes

Worth recording because the first three explanations were all wrong. A
striped slab stood on the road beside the car, and it was not the rival car,
not the lamp meshes, not the glows, not the spots, and not the threading
(one and two threads agreed exactly). `--view` at the same camera was clean.

It was the **skydome**. `--play` had pulled the far plane in to the cull
distance on the theory that a shorter one was cheaper, and the dome, which
is scaled to sit inside the far plane, came in with it. The dome surrounds
the camera, so it always has a great circle at w = 0 whose triangles get cut
at the near plane — and the closer the dome, the more violent that cut. At a
few hundred metres it threw screen-wide slivers across the road.

Nothing in the rasteriser reads the projected z — depth is 1/w — so the short
far plane had bought nothing in the first place. Both are back to what the
still path uses.

## Lights

`flags` on a car part's render slot is a **lamp state mask**, not the map's
day/night gate. Each lamp part carries one slot per state, each with its own
lens mesh and its own light record out of `racers.rpk`:

```
flags  1   brake         0x0f  fakespot  red 0.5    range   5
flags  2   reverse       0x13  fakespot  white 0.3  range  20
flags  4   lights on     0x08  spot      white 0.2  range 250   (head)
                         0x11  fakespot  red 0.4    range   5   (tail)
flags 16   left  indic.  0x26  fakespot  amber      range  80
flags 32   right indic.  0x26  fakespot  amber      range  80
```

Left carrying 16 and right 32 is what says these are indicators rather than
one amber lamp. "fake" means the record never reaches the hardware: it is a
glow and nothing else, which is why a taillight has a range of five metres
and still reads at night.

The play loop drives the mask from the car — lights on whenever the world is
dark, brakes on the pedal, reverse when it is rolling backwards — and for
each slot that is on it stamps the lit lens (drawn self-lit, so the hour
never dims it), adds a spot for a real light and a glow for a fake one. Both
cars get this, so the rival's brake lights come on when it brakes.

Getting there needed the part cfg's extra `render` lines, which `buildCar`
was discarding: only the first is the part's own body, and the rest were
being thrown away along with every light in the game. They are resolved
where the part's pack — and so its dependency table — is still in hand.

The street lamps already lit the cars; that comes free from the same
`lit.points` the city uses.

Headlights cost about a fifth of the frame, because they are evaluated per
pixel: a beam pool falls across road triangles far too big to interpolate
across. A per-triangle cone test at setup (`ReadyTri::spotMask`) recovers
some of it, but not much — the record is a 58° cone reaching 250 m with
`1/(1 + 0.03d)` falloff, so it genuinely reaches most of what is on screen.
Folding spots into the vertices for small triangles was tried and is slower:
a sub-pixel triangle costs one evaluation per pixel and three per vertex,
and the city is mostly sub-pixel triangles.

## Collision

The vehicle model is planar — position, heading, body-frame velocities, yaw
rate — and so is the collision. A car is an oriented box on the ground and
the response is an ordinary impulse at the contact point, which the planar
state carries exactly: a point `d` from the centre moves at
`v + r·(d.z, −d.x)`, which falls straight out of the model's own integration.

* **Car to car** is a separating-axis test over the four box axes, then
  positional separation by inverse mass, a normal impulse with restitution,
  and a Coulomb-clamped friction impulse. The box footprint comes from the
  car's own data: the wheelbase the physics model already derives, plus the
  track width from the cfg's wheel positions.
* **Car to world** had no shipped collision to read. The install has 115
  physics meshes in 3,224 `.scx` files and they are all car parts — the city
  has none. So the walls come from the rendered geometry instead, found per
  frame around each car through the culling grid that already answers "what
  is near here". Near-vertical triangles within reach of the car's height
  become ground-plane segments with the height band they span, which is why
  driving under a bridge is free. Driving off the road finds 123 wall
  segments within reach on an average frame and 275 at the worst, and a run
  steered deliberately into the buildings takes 16 to 18 contacts in 300
  frames instead of passing through.

`--collide` runs the solver against cases with known answers: that separated
cars do not interact, that momentum is conserved and no energy is created in
a rear-end shunt, that two cars at the same speed are pushed apart but not
slowed (there is no closing velocity for an impulse to act on), that a
glancing blow turns the car, and that a wall is immovable but a bridge
soffit is not a wall.

## Input, the way the engine reads it

`controllable <id>` is the script's whole part in driving; after that the
engine takes the car's controls from `java.io.Controller`'s axes, which is
why `user_GetAxisVal` is native and nothing in the 1,685-class corpus reads
it. So the keyboard now goes in through those axes and is read back out
through that same native, rather than straight into the vehicle model.

Better still, the bindings are the player's own. `Input.initControllers`
loads `save/controls/active_control_set` — 51 bindings and 4 smoothing
records — and a binding is `(axis, device, key, f0..f3)` where `f3` is what
the axis reads while that key is held:

```
steer      key 203 LEFT  +1     key 205 RIGHT  -1
throttle   key 200 UP    +1
brake      key 208 DOWN  +1
handbrake  key  57 SPACE +1
gear       key  30 A     +1     key  44 Z      -1
```

Entries with device −1 are the unbound joystick slots. The keys are
DirectInput scan codes — `java.io.Input`'s own `RCDIK_*` constants — so the
window maps X11 keysyms to those and asks the control set what each axis is
worth. Gear changes are A and Z because that is what the shipped control set
says, not because this harness chose them. `drive` mode never boots the
script, so it has no control set and falls back to the arrow keys.

`Input.setAxisSmooth` is how a key press becomes an analogue value, and the
steering ramp uses its rate when the control set gives one.

One catch, which read as a dead throttle for a while: `user_GetAxisVal` is an
**instance** method, so it has to be called on the player's own Controller —
`GameLogic.controllers[0]`, which is what `GameLogic`'s constructor assigns to
`player.controller`. Called on nothing it gets as far as the host's
nil-receiver guard and no further, and every axis reads zero while the table
behind it holds the right values. `drive` mode never boots the script, so
there is no Controller to call and it reads the table directly.

## Switches for when something looks wrong

Chasing the striped slab was four wrong theories deep before the right one,
and these are what finally cornered it. All are environment variables and
all are off by default.

| | |
|---|---|
| `SLRR_NO_SKY` | do not draw the skydome |
| `SLRR_NO_CARLENS` | no lit lamp lenses |
| `SLRR_NO_CARGLOW` | no glow sprites on the cars |
| `SLRR_NO_CARSPOT` | no headlight spots |
| `SLRR_NO_RIVAL` | do not stamp the other car |
| `SLRR_BIGTRI` | report any triangle whose screen box covers a sixth of the frame, with its clip-space w — which is how the near-plane slivers were identified |
| `SLRR_PLAY_CAM` | print the camera each frame, so `--view … cam …` can reproduce a frame through the still path |
| `SLRR_LAMPS` | list every lamp slot each car carries, resolved |
| `SLRR_LAMPDUMP` | the light records behind them |
| `SLRR_BINDINGS` | the control set's own key bindings per axis |
| `SLRR_CARPICK` | why each candidate car was accepted or rejected |
| `SLRR_DRIVETRACE` | the controls and state going into the vehicle model |
| `SLRR_NATTRACE=<name>` | trace one native's dispatch |
| `SLRR_SECTION_TRACE` | every `changeActiveSection`, with its caller |

Comparing `--play` against `--view` at the same camera is the single most
useful check: `--view` is the unchanged still path, so anything that differs
belongs to the play loop.

## Still open

* Indicators are decoded (flags 16 and 32, amber fakespots) but nothing
  drives them — there is no indicator input.
* The lens-flare rays and ghost discs are still not drawn; only the glow
  element is.
* Collision is between boxes, not meshes, and there is no damage model.
* Wheels do not turn or steer visually; the car is stamped as one rigid
  assembly.
