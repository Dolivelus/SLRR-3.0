# Engine, drivetrain and suspension: what the game does, and what to build (2026-12-31)

Read from the lifted car step (`Chassis_physWheelTick` 0x454500, src/gen/engine_53.cpp) and the
WheelRef setters, on top of claude/fuel-and-engine-model.md and claude/suspension-springs-findings.md.

## Drivetrain, as the engine has it

- **Engine**: torque table (dyno, 250 rpm steps) x throttle, crank speed car+0x1E18, inertia from
  the Chassis (engine_inertia); friction viscous (the host now adds a constant and a pumping part,
  part-throttle mapping and fuel heat: src/engine_model.cpp).
- **Each wheel's share of the drive** is `wheel+0xCC` (WheelRef.setDrive, with a twin at +0xE0 used
  as the wheel's rotational inertia in the coupling). Non-driven wheels have 0.
- **Clutch (0x4558C4-0x45598C)**: no friction limit. The crank speed and the driven wheels' mean speed
  times the gear ratio are blended toward a common speed weighted by the inertias, by
  `(1 - clutch pedal [car+0x1DBC]) x const`. So it never slips because the torque is too much; it
  only slips while the pedal is down. No clutch kick, no burnout on the clutch, no stall from
  dumping it (beyond the engine's own idle logic).
- **Differential (0x4554A0-0x455614)**: the driven wheels' mean spin weighted by their shares
  (`car+0x1E14`), then every driven wheel is pulled toward it by `dt x |difference| x [type+0xA24]`
  (capped at the whole difference): a viscous coupling whose strength is one number per car. Not
  an open diff (equal torque), not a clutch LSD (preload, ramps, 1/1.5/2-way), not a Torsen
  (bias ratio), not locked; front/rear split only through the shares.
- **No driveline compliance**: crank, gearbox, shafts and wheels are rigid once coupled.

## Suspension, as the engine has it

- **Each wheel is a spring constraint from the body to the road** (0x491100): length includes the
  wheel's radius, force `(L - rest) k + 2 c v`, push only, a rigid stop below the minimum length.
  **The wheel has no mass of its own**: no unsprung mass, so no wheel hop, no tyre load rippling
  over bumps, no wheel tramp under braking.
- **Anti-roll bars exist**: pairs at `[type+0x44]` (count), entries from `+0x4C` (wheel a, wheel b,
  stiffness, damping): force `k ((L_a - r_a) - (L_b - r_b)) + c (v_a - v_b)`, opposite on each side
  (0x455644-0x4556F7, into constraint+0x78).
- **Roll centre**: the instant centre (wheel+0x27C..0x290, set by setInstantCenter) moves where the
  wheel's force acts on the body (jacking) — 0x456916-0x456983.
- **Geometry is static**: camber, toe, caster are a fixed wheel rotation (setYpr, wheel+0x90);
  `setArm` / `setHub` pickups are drawn only. No camber gain with travel, no bump steer, no roll
  steer, no caster change.
- Host additions so far (src/tyre_model.cpp): motion ratio, tyre spring in series, bump rubbers,
  two-stage dampers, caster for the FFB.

## What can be built

### Suspension (node-beam, to sit under the node-beam tyre)

1. **Unsprung mass per corner** (hub + brake + rim + tyre, from the parts' masses): a vertical
   degree of freedom between the spring/damper (to the body) and the node-beam tyre's vertical
   spring (to the road), integrated in the spring solve's hook with substeps. The engine gets the
   spring/damper force on the body; the tyre gets its real, rippling load. Gives wheel hop, kerb
   strikes, the tyre going light over bumps, axle tramp.
2. **Kinematics from the pickups**: MrSir's parts already call setArm/setHub with arm and hub
   points; solve the strut / double wishbone / trailing arm for camber, toe and caster at the
   current travel and write the wheel's rotation each step: camber gain, bump steer, roll steer.
   The node-beam tyre's camber then comes from real geometry.
3. **Anti-roll bars**: check what MrSir and the stock parts set, make them tunable, and give them
   the same two-stage treatment as the dampers if needed.
4. The renderer moving the wheel with its travel (with 1., the hub moves on its own).

### Engine and drivetrain

1. **Clutch with a torque limit**: friction torque up to `mu x clamp force x pedal`; above it, it
   slips. Clutch kicks, launches, stalls, burnouts; the wheel's FFB feels it.
2. **Real differentials** in place of the viscous pull: open, clutch LSD (preload, ramp angles:
   1-way, 1.5-way, 2-way), Torsen (bias ratio), locked/welded; per axle and a centre diff for AWD.
3. **Driveline compliance**: a torsional spring and damper between the gearbox and the wheels
   (shunt on throttle changes, driveline wind-up, wheel hop on launch).
4. **Turbo spool** (boost builds with exhaust flow, not at once), if the dyno's turbo map allows.
5. Rev limiter type (hard cut / soft), engine stall below idle with the clutch in.

## Status (2026-12-31, written, not yet run)

- Unsprung mass: `unsprung_mass 1` (src/tyre_model.cpp `unsprungSolve`; `unsprung_mass_kg`,
  `tyre_damping`). Quarter-car check offline: stable at 1 ms, static tyre load = (body + wheel) g.
- Geometry: `suspension_geometry 1`: camber + travel / |instant centre x|, body roll from the travel
  across the track (replacing the load-transfer guess); `bump_steer` deg per cm.
- Anti-roll bars: they work in SLRRM (`add_rollbar`; the stock SLRR script has the command commented
  out, so its bars do nothing). The physics mod's Swaybar.java makes every bar tunable (50-200 %,
  61 steps instead of the adjustable ones' 300,000) with its damping (2-30 % of the force).
- Clutch and differential: docs/drivetrain.md.
- Turbo spool, compression across the rev range, fuel use with a tank: docs/fuel-model.md (2027-01-01).
- Aerodynamics (downforce, ground effect, yaw) and wings: docs/aero.md (2027-01-01).
- Not yet: driveline flex, body stiffness, damage (deformation, dents, scratches, detach, splitting).
