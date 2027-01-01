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
- **Scratches**: every contact scrapes the paint there (strength + 0.08 + E / 20 kJ, to 1; radius
  0.2 m; 16 a car). The fragment shader greys the paint to bare metal in fine streaks.
- **Alignment**: a hit within 0.6 m of a wheel above 2 kJ bends its toe (to +-2 deg) and camber (to
  -2.5 deg) by E / 50 kJ: the car pulls, and the node-beam tyre runs with the bent toe and camber.
- **Radiator**: a front hit above 4 kJ cracks it (E / 60 kJ, to 1); the engine heats with it while
  it runs (`0.6 x share x (0.3 + rpm / 6000)` deg C a second) and, past 105 deg, loses power.

`damage_dent_scale`, `damage_scratch_scale`, `damage_visual 0`, `damage_mechanical 0`,
`damage_log 1` (each impact: impulse, mass, energy, where).

Not yet: parts falling off differently, splitting a part (a bumper in two).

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
