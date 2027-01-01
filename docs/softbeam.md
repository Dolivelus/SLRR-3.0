# Soft-beam body (2027-01-01)

`softbeam 1` in physics.cfg (with `damage_model 1`). Written from scratch in the spirit of Rigs of
Rods' node-beam bodies; no RoR or OpenSLRR code (their crash solver is RoR-derived GPL).

## Why the first damage did nothing

At 1000 Hz the game's collision callback (0x457850) reports the impulse of each physics step, and
a crash is spread over tens of steps: every hit in the log read 0-1 N s. The energy was worked out
per step as J^2 / 2m, so it came out near zero - no dents, no scratches - and the weighting that was
meant to make a crash take a part off made parts harder to knock off.

Now a hit is an **episode**: every step of contact within 0.8 m of the last, until 60 steps pass
without one. Its energy is the work done on the car, the sum of each step's impulse times how fast
the two bodies were closing along the normal (sum J v = integral F v dt). Dents (when the soft-beam
is off), scratches, bent wheels and the radiator take the episode's energy when it ends; a part's
damage during it is weighted by the speed change so far (sum J / m over 5.5 m/s).

## The body

Each car that is hit gets a lattice of 5 x 3 x 9 nodes (across, up, along) in its box: the wheel
mounts' box, 12 cm beyond the wheels' sides, from 0.2 m below the mounts to 1.1 m above them, and
0.95 m ahead of the front axle and behind the rear one. Every node is joined to its neighbours in
the 13 directions of a cube's faces, edges and corners (about 1,700 beams).

- **A hit** pushes the contact point in by the work it does, over the force the structure gives way
  at: `J x closing x softbeam_absorbed (0.6) / softbeam_crush_force (250 kN)`, at most 2 cm a step,
  split over the 8 nodes around it (the least-norm split of the trilinear weights, so the point
  moves by the push). The push is plastic at the point.
- **Beams** are position-based: each of `softbeam_iterations` (4) passes pulls every beam toward
  its rest length by `softbeam_beam_stiff` (0.5) of the error, the pushed nodes held, so the crush
  drags the neighbours. A beam strained past `softbeam_yield` (1.5 %) keeps that as its new length.
- **The frame** holds every node to its place: the cabin (the middle 5 of 9 along, inside the sills)
  by `softbeam_core_hold` (0.35) a pass, the crumple zones and outer sides by 0.03. A node more than
  1 cm off its place takes the new one. None goes further than `softbeam_max_crush` (0.55 m).
- It only works while a car is being hit and for 30 steps after. A repair lays a new one.

Offline check (a 1.3 t car stopped over 60 ms; head on a little off centre, and on the driver's door):

```
softbeam self-test: 1300 kg, box 1.7 x 1.4 x 4.2 m, stopped over 60 ms
  front   5 km/h (   1.3 kJ): 0.000 m at the hit, 0.000 m in the cabin, 0.000 m most
  front  15 km/h (  11.3 kJ): 0.008 m at the hit, 0.000 m in the cabin, 0.008 m most
  front  30 km/h (  45.1 kJ): 0.103 m at the hit, 0.000 m in the cabin, 0.103 m most
  front  50 km/h ( 125.4 kJ): 0.352 m at the hit, 0.000 m in the cabin, 0.352 m most
  front  80 km/h ( 321.0 kJ): 0.516 m at the hit, 0.001 m in the cabin, 0.516 m most
  side    5 km/h (   1.3 kJ): 0.000 m at the hit, 0.000 m in the cabin, 0.000 m most
  side   15 km/h (  11.3 kJ): 0.008 m at the hit, 0.000 m in the cabin, 0.008 m most
  side   30 km/h (  45.1 kJ): 0.095 m at the hit, 0.000 m in the cabin, 0.095 m most
  side   50 km/h ( 125.4 kJ): 0.312 m at the hit, 0.001 m in the cabin, 0.312 m most
  side   80 km/h ( 321.0 kJ): 0.542 m at the hit, 0.012 m in the cabin, 0.542 m most
```

## Drawing it

Every mesh drawn on the car goes through the same field (src/d3d9gl.cpp, `kSbBendGlsl`): into the
car's frame, the trilinear blend of the 8 nodes around it (outside the box, of its nearest face),
back into the mesh's frame. The wing and the engine behind it move together, so a crush does not
put one part inside another. The scratches are drawn as before.

## Not yet

- The body does not change the car's collision shape or mass; the rigid body still does the
  colliding. The bent wheels come from the hit's energy, not from the lattice.
- The game's own crumple (its lattice on the body mesh) still runs on top.
- Android: the shader needs about 110 more vertex uniforms; weak GPUs (256) may refuse it.

## Checked in game (2027-01-01)

`SLRR_DAMAGE_POKE=<world step>` gives every racer a 50 km/h hit on its left rear corner at that
step (as the collision would report it). Quick race, step 45,000: the AI's MC GT took 75 kJ and
its rear quarter was crushed 0.36 m, drawn bent through the lattice. Finding that also found two
wrong reads: every car's pose was taken in the tyre hook, which missed the cars (no pose, so no
teleport guard either), and the wheel count is on the car's type (+0x1F40 of the car step's
`this`), not the car - aero's axles, the differential's driven wheels and the damage's wheels all
read 0 wheels before.

## Primary (2027-01-01)

`softbeam_primary 1` (the default with `softbeam 1`): the game's own crumple is left out. A hit
used to bend the car's lattice at car+0x8C (0x48DBB0, called from the collision at 0x457D16 and
for parts at 0x47573D), which bent the body mesh on the CPU while the rigid parts inside stayed;
now that call returns at once and the soft-beam body does all the bending. The parts' damage, the
falling off and the hinges are the game's as before. Not kept across a save yet: a reloaded car is
straight (its parts' condition is kept).
