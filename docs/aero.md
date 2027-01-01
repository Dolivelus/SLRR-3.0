# Aerodynamics (2027-01-01)

`src/aero.cpp`, `physics.cfg`: `aero 1` (player's car and racers). The game has one drag force,
`-Cd* |v|^2 v_hat` at a drag centre (type+0x8FC, coefficient type+0x908; car step 0x456A80-0x456D2D)
and nothing else. Added at the aero prelude (0x456A57, tools/lift_patches.txt):

- **Downforce per axle**: `1/2 rho V_fwd^2 ClA` at each axle (the wheels' mounts), `aero_cla_front`
  / `aero_cla_rear` in m^2 (+ = down; default 0.05 / 0.10, about a road car).
- **Ground effect**: x `clamp(1 + aero_ground_effect x travel / 0.1 m, 0.5, 1.8)` per axle, travel
  from its ride height (needs `suspension_geometry 1` or `unsprung_mass 1`): a nose that dives
  under braking gains front downforce, a squatting rear gains rear.
- **Yaw**: drag x (1 + `aero_yaw_drag` sin^2 beta) on the car's own Cd*; a side force
  `1/2 rho V^2 aero_side_area sin beta cos beta` at the centre of pressure `aero_cp_offset` m behind
  the middle of the axles (a weathervane: it steadies the car, and a big wing far back more so).
- Forces go straight into the body's force and torque accumulators (state +0x28 / +0x88).
- `aero_log 1`: a line a second per car.

Next: downforce and drag from the aero parts themselves (spoilers, splitters, diffusers: the game
adds their drag per mesh in Part_accumulateMeshDrag 0x46A250), in place of the two numbers.
