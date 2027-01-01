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

## Wings (2027-01-01)

Chassis.pmTellCar (physics mod) walks every part on the car for Wings (J2 spoilers and the rest
that extend `Wing`) and adds each one's downforce to the rear axle's ClA: area `0.3 m^2 x scale^2`
(the tuning menu's Scale), lift coefficient `0.1` per degree of angle of attack (the tuning pitch,
plus 3 deg for the profile's camber), stalling past 16 deg (1.6 falling 0.08 a degree). A wing's
own drag goes onto the car's C_drag (+0.03 per m^2 of ClA). The host adds it to `aero_cla_rear`
(the body's own). The per-car mailbox (0x62AC10 + 64 i) carries the car's engine address
(getIndexedAddr(0x70) - 0x70), so the host keys it to the car. Not yet: front splitters (the
bumpers that describe an adjustable splitter have no number behind it).
