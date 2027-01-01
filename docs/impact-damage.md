# Impact damage, heat and engine resistance (2027-01-01)

## Damage from the impact's energy: `damage_model 1`

`src/impact_damage.cpp`, a hook on the car's collision callback (vtable slot 17, 0x457850:
`[esp+4]` the car, `[esp+8]` the contact, `[esp+0xC]` the impulse). What the game does there stays:
it scales the impulse by the car's damage multiplier (car+0x1EF0) and bends the car's deformation
lattice, a cubic Bezier box (0x48E440 maps a point into it, 0x48E240 its Bernstein weights), and its
parts. On top, from the energy `E = J^2 / 2m` (a 30 km/h hit on a tonne ~35 kJ, a brush < 1 kJ):

- **Dents** where it hit (above 300 J): radius `0.12 + 0.12 sqrt(E / 10 kJ)` m (max 0.5), depth
  `4 mm sqrt(E / 100 J)` (max 0.12 m), into the body along the contact normal; a hit on a dent
  deepens it. 24 a car. The renderer pushes the car's vertices in:
  `P += push (1 - d^2/r^2)^2` (src/d3d9gl.cpp, `dmgBend`), for every mesh of the car (matched by
  its draw being within 3.5 m of the car's body, at the renderer's 10x scale).
- **Scratches** (a repaint takes them off, below): every contact scrapes the paint there (strength + 0.08 + E / 20 kJ, to 1; radius
  0.2 m; 16 a car). The fragment shader greys the paint to bare metal in fine streaks.
- **Alignment**: a hit within 0.6 m of a wheel above 2 kJ bends its toe (to +-2 deg) and camber (to
  -2.5 deg) by E / 50 kJ: the car pulls, and the node-beam tyre runs with the bent toe and camber.
- **Radiator**: a front hit above 4 kJ cracks it (E / 60 kJ, to 1); the engine heats with it while
  it runs (`0.6 x share x (0.3 + rpm / 6000)` deg C a second) and, past 105 deg, loses power.

`damage_dent_scale`, `damage_scratch_scale`, `damage_visual 0`, `damage_mechanical 0`,
`damage_log 1` (each impact: impulse, mass, energy, where; parts that fall off, hinges that open).

## Parts falling off

The game already drops parts: every part a hit reaches is damaged through its type's damage call
(0x474DB0, vtable slot 0x44: `amount x [0x6185C8] x type+0x11D4 / strength` off the part's tear,
instance+0xB4; strength is the cfg's `damage`), and at 0 tear the part is dropped as the garage's
`remove` does (0x472B30: its connections marked loose, its own body freed with real physics, its
script's `falloff()` called). What changes:

- **By energy, not impulse.** The amount was the impulse, so leaning on a wall wore a bumper off as
  surely as a crash. It is now weighted by the hit's speed change, `dv / 5.5 m/s` (at most x4):
  damage ~ J x dv ~ energy. A 20 km/h hit does what it did; a 40 km/h one about twice that per
  impulse; a lean or a nudge next to nothing. `damage_detach_scale` (1).
- **Hinges spring open.** A part with a `flap` (doors, bonnet, boot) whose tear falls below
  `damage_flap_tear` (0.35) is opened on its hinge (the game's flap, 0x474B00, mode 3, between the
  world's steps) and swings there until it is torn off. `damage_flap_open 0` turns it off.
- **A bumper in two** (`damage_split`, on). The renderer follows every mesh drawn on a damaged car
  in the car's frame. One that leaves its place (over 12 cm or visibly turned) within 1.5 s of the
  game dropping a part near it is that part. If it is long across the car (over 0.9 m, at least
  1.5x as wide as it is tall or deep) and the hit was off its middle (over 15 % of its half-width),
  it splits at its middle: the game's loose body is drawn as the half that was hit, and the other
  half stays on the car, drawn at its old place with the same mesh, buffers and material, both with
  a torn edge. A hit on that half since (over `damage_split_energy`, 8000 J, within 0.6 m of it)
  takes it off too: it falls as a loose piece of its own - a box with gravity, bounce (0.2),
  friction (0.6) and tumbling, on the ground under the car.
- **A repaint fixes the scratches.** The renderer keeps each part's texture (and how often the
  engine has written to it) and material colour; when the paint shop changes either - spraying
  into the texture, painting the whole part - the scratches inside that part's box are gone. Dents
  stay until a repair.
- **A repair** (the part type's repair, 0x4748F0: Vehicle.repair, the garage) clears the car's
  dents, scratches, bent wheels, radiator and split halves.

## Through a wall, and parts inside parts

- **Teleport guard** (`teleport_guard`, on). Each car's body is noted before every world step; a
  step that moves it further than it can move (over 0.5 m, or 2.5x its speed times the step) is
  undone: the body, its wheels' and its open hinged parts' bodies go back by the jump. An open
  bonnet driven into a wall went through it, and its hinge dragged the car after it. Moves the game
  makes between steps (a reset, the start grid, the garage) are not steps, so they stand. The log
  says when it acts (`thrown ... put back`). `damage_flap_shut 1` also shuts an open hinged part
  as soon as its own body touches something (off: shutting one that has been pushed away moves the
  car to it).
- **Dents move the whole column.** A dent pushes everything within its radius of the line through
  it along its normal, from the skin to three radii in, instead of a ball around the contact: the
  fender and the engine behind it move together, so a dent no longer pushes one into the other. The
  game's own crumple (its lattice bends the body mesh but not the rigid parts bolted inside) can
  still put a wing into an engine.

Limits: the loose half is drawn with the car, so it shows while the car is drawn; it does not
collide with cars, and it lies on a flat ground taken at the moment it fell. The split is the
renderer's: the game's loose body still collides as the whole bumper.

## Heat

- **Engine temperature** (`engine_temperature 1`, car+0x1E5C): cold oil drags (friction up to 2x at
  0 deg C, fading out by 70), a hot engine retards its spark and breathes hot air (-1.2 % a degree
  past 105, to -40 %).
- **Tyre temperature** (`tyre_temperature 1`, node-beam tyres): half the sliding work and the rolling
  hysteresis (1.2 % of the load x the speed) heat 4.5 kJ/K of tread, the air cools it
  (15 + 4 W/K per m/s). Grip `1 - 0.00004 (T - 85)^2` (cold 25 deg C -14 %, floor 0.75), and the air
  inside warms with it (ideal gas), so a hot tyre is a harder tyre. `[nodebeam]` lines show it.

## Engine resistance

A 5-10 % throttle could rev a car out: the game's engine friction is only viscous and small, and the
part-throttle map gave a small opening too much at high rpm.

- `engine_friction 1`: friction that grows with rpm like a real engine's (friction mean effective
  pressure): `peak x (0.05 + 0.08 x + 0.10 x^2)`, x = rpm / the top of the table: about 5 % of the
  peak torque at idle, 23 % at the top; against the rotation, never more than stops the crank in a
  step, faded out toward idle (the game's idle control opens the throttle against its own friction
  only). `engine_friction_idle`, `_linear`, `_square`.
- `throttle_map_high_rpm` (0.5): the part-throttle exponent now falls to below 1 at the top, so 10 %
  pedal gives ~5 % of the torque there (it was 10 %), under the friction: it holds a few thousand rpm
  and no more.
