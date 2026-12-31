# Node-beam tyre (2026-12-31)

`src/nodebeam_tyre.cpp`, `physics.cfg`: `tyre_nodebeam 1`. Used for the player's car and the
racing AI (`nodebeam_cars player|racers|all`, default racers). Traffic, police and the street racers
parked in the traffic keep the game's tyre (with src/tyre_model.cpp's flex and camber).

## Which cars

A brain's step is 0x42D6A0 (`natives.txt 42d6a0=brainStep`, `[esp+4]` = the brain). Its mode is
`[brain+0x259C]` (1 suspended, 2 `AI_race`, 3 `AI_spline`, 4 follow, 6 traffic, 7 go to a point,
8 the grid; from the command parser at 0x42E270), its car
`[[brain + 0x2310 + 16 [brain+0x2424] + 0xC] + 0x124]` (the controllable it was given; found by
scanning a quick race's brain for its car). A car is a racer from
its brain's first racing mode (2, 3, 8) until the brain goes back to the traffic (6). The player's
car is the one the force feedback is asked for (src/steering.cpp).

## What the engine hands over

The wheel step (0x454500) calls the slip-state integrator 0x43BBD0 with the tread's speed
`[ebp-0x34]`, the ground's speed along the wheel `[ebp-0xC8]` and across it `[wheel+0x140]`:

    k = (tread - ground) / |ground|        th = atan(across / |ground|)        S = |(sin th, cos th k)|

then the tyre evaluator 0x43BA80 gives one force F for S and splits it along the slip:
`Fy = F sin th / S`, `Fx = F cos th k / S`. The node-beam tyre takes the slip *velocities*
(lateral `across`, longitudinal `tread - ground`) and gives back its own Fy, Fx through the same
split, with S = 1, `sin th = Fy / F`, `k = Fx / (F cos th)`. The engine's own slip state is put
back before its second 0x43BBD0 call, so its low-speed logic is untouched.

## The model

**Ring.** N nodes (60) fixed on the rim at `psi_i = 2 pi i / N`, turning with it
(`phase -= tread / r * dt`). Node spacing `ds = 2 pi r / N`.

**Carcass (sidewall + cords).** Each node can move sideways (u) and along the tread against the
rim: string on an elastic foundation,

    (k_s + 2 k_c) u_i - k_c (u_{i-1} + u_{i+1}) = f_i
    k_s = kappa ds          sidewall, kappa = 1.8e6 N/m^2 x (0.3 + 0.7 p / 2.2 bar)
    k_c = T / ds            cords,    T = p r w + 1500 N   (w = tread width 0.2 m)

Along the tread the same with 2.5x the foundation (4.5e6) and 3x the tension (the belt). A point
load bends the carcass over the decay length `sqrt(T / kappa)` (about 9 cm) each side, which is why the
whole patch moves together and why the force builds up as the tyre rolls.

**Contact patch.** Deflection `delta = Fz / k_t` (k_t the tyre's vertical stiffness from its
pressure, the Tyre.java mailbox), half-length `a = sqrt(2 r delta - delta^2)`. A node is in the
patch when `|r sin beta| < a` at the bottom. Its load share is a parabola,
`q_i ~ 1 - (s_i / a)^2`, normalised to `sum q_i = Fz`, so nodes enter and leave with no load and
the force does not jump as they pass.

**Tread blocks (the rubber).** One per node. In the patch its tip holds the road and its base
moves with the carcass, so its shear grows each step by

    b_i <- b_i + v_slip dt + (u_i(new) - u_i(old))

and its force is `k_b (b + tau db/dt)`, `k_b = c_p ds`, tau = 1.5 ms. A block whose force would
pass `mu_peak q_i` slides; a sliding block carries `mu_k q_i` along its shear. A block entering
the patch starts unsheared; one leaving it lets go.

**Friction.** `mu_k = mu_slide + (mu_peak - mu_slide) exp(-max(0, v_slip - 0.12 v) / (0.3 v + 0.5))`
(v the rolling speed): peak friction up to the car's own peak slip, falling to the sliding value by
S ~ 1, the shape of the car's own curve.

**The solve.** Per step, for the patch and 2.5 decay lengths either side (outside, the carcass is
at rest): the sticking blocks' stiffness goes on the carcass's diagonal,

    (K + k_eff) u = -k_eff b_pred + k_b (tau/dt) b_old,    k_eff = k_b (1 + tau/dt)

solved by Thomas (tridiagonal), both directions; then each block is checked against its friction
limit, and the solve is repeated with the sliding ones' friction as loads (3 passes at most).
Nothing is explicit, so it is stable at any rate.

**Output.** `Fy = sum f_lat`, `Fx = sum f_lon`, `Mz = -sum f_lat s_i` (pneumatic trail
`Mz / Fy`), the share of the patch sliding, and the sliding power `sum mu_k q_i v_slip`.

## Calibration to the car's own tyre

Every 50 ms (or when the load moves 15 %) the game's evaluator is asked, at the wheel's load, for
F at S = 0.04..0.28 (the peak -> mu_peak), at S = 1 (mu_slide) and at S = 0.02 (the slope C).
The blocks start at the brush stiffness for that slope, `c_p = 1.6 C / (2 a^2)`, and are trimmed
while rolling at small slip (S 0.4-3 %) so the whole tyre, blocks and carcass in series, has the
car's own slope. So a car keeps its grip and its small-slip feel; what is new is everything past it.

Offline (Fz 4 kN, 20 m/s, a tyre with mu 1.1/0.85 and C 60 kN):

| lateral slip | Fy | trail |
|---|---|---|
| 0.01 | 0.16 Fz | 34 mm |
| 0.04 | 0.57 Fz | 20 mm |
| 0.10 | 1.05 Fz | 3 mm |
| 0.14 | 1.09 Fz (peak) | 0 |
| 0.30 | 0.99 Fz | 0 |
| 0.50 | 0.93 Fz | 0 |

Relaxation length 0.10 m. Combined (lateral 0.05 with longitudinal slip 0 / 0.06 / 0.1):
|F| 0.68 / 1.03 / 1.09 Fz, the lateral force giving way as the longitudinal one grows. A car
creeping 1 cm/s is held (780 N after 2 mm): it does not slide off a slope.

The sidewall was 7.6e5 at first; in a drive the tyre then reached only 60-70 % of a stiff car
tyre's slope even with the blocks trimmed to their limit (the carcass was the soft link), so it is
1.8e6: 100 / 96 / 86 % of a 60 / 90 / 125 kN tyre's slope before the trim.

Cost: 4.2 us a wheel step (one core), so 8 cars at 1000 Hz take about 13 % of a core.

## What scales with what

- **Radius**: the wheel's own (`wheel+0x60`): node spacing, patch length, the ring's turning.
- **Width**: the wheel's own, `WheelRef.setWidth` (kept halved at `wheel+0x1D4`, 0x4416C0); the
  cords' tension is `p r w`, so a wider tyre has a stiffer carcass. `nodebeam_width` only when the
  part gives none.
- **Pressure** (garage): cord tension, sidewall stiffness (0.3 + 0.7 p/2.2), the vertical stiffness
  and so the patch length (the Tyre.java mailbox).
- **Load**: the patch length (`sqrt(2 r Fz / k_t)`), each block's grip, and the car's own curve is
  re-read at the current load every 50 ms (the game's load sensitivity carries over).
- **Compound / grip**: the car's own tyre (peak and sliding friction, slope).
- **Physics rate**: implicit, so any `physics_hz`; dt comes from the step.
- **Cars**: the cost is per wheel (4.2 us), so it grows with the number of racers; traffic costs
  nothing extra.

## Squeal

`src/tyre_squeal.cpp`, `tyre_squeal 1` (on), `tyre_squeal_volume`, `tyre_squeal_replace 1` (the
game's skid loop, recognised by its first samples against `sound/wav/surface/*.wav`, is left out).
Per wheel of the player's car:

- loudness `0.09 x volume x P / (P + 8 kW)`, P the sliding power;
- tonal share `1 - |sliding - 0.45| / 0.45`: the stick-slip at the back of a partly sliding patch
  is a tone; a fully sliding patch is a scrub;
- pitch `600 Hz + 14 Hz per m/s`, lower as more slides and with load, 500-1500 Hz, wandering a few
  per cent; tone `sin f + 0.45 sin 2f + 0.2 sin 3f`, amplitude-modulated at the block passing rate;
- scrub: white noise through a band-pass at 1.8 kHz;
- left wheels lean left, right wheels right; every target followed over 25 ms.

## Settings

| key | default | |
|---|---|---|
| `tyre_nodebeam` | 0 | on/off (`SLRR_NODEBEAM=0/1` overrides) |
| `nodebeam_cars` | racers | `player`, `racers` (player + racing AI), `all` |
| `nodebeam_nodes` | 60 | 24..180 |
| `nodebeam_width` | 0.20 | tread width, m (cord tension) |
| `nodebeam_sidewall` / `_long` | 1.8e6 / 4.5e6 | foundation, N/m^2 at 2.2 bar |
| `nodebeam_damping` | 0.0015 | block damping, s |
| `nodebeam_peak_slip` / `nodebeam_slide_fall` | 0.12 / 0.3 | the friction's shape |
| `nodebeam_adapt` | 1 | trim to the car's own slope |
| `nodebeam_log` | 0 | `[nodebeam]` lines |

## Bending the mesh (in progress)

What the engine gives, read from Slrr_GI.exe:

- `wheel+0x22C` is the wheel's **car** (WheelRef.getPos 0x441B60 reads `[[wheel+0x22C]+0x13E4]`
  to get the wheel's index).
- The car's game object answers query channel 6 (`Engine_queryGameRefChannel` 0x426470, the scene
  object at `[ref+0xC]`, type at `+0x4C`); its render data `[obj+0xC]` holds a **block per wheel**
  at `+0x1F44 + 200 * index`: the wheel's visual position (x, y with `-[+4] + [+0x38] + [+0x3C]`, z)
  — the hub the renderer draws the wheel at.
- The GL backend (src/d3d9gl.cpp) records every `SetTransform` and draw on the engine thread and
  replays them on the render thread, generating the fixed-function vertex shader itself (~line
  1150), so a tyre can be bent in that shader: no change to the game's meshes.

The plan:

1. Physics side, per node-beam wheel each step: the ring resampled into ground-fixed bins (angle
   from the road, so it does not matter how far the rim has turned): flattening, sideways and
   along-the-tread displacement; plus the radius and the deflection.
2. Record side: a draw whose world translation is a node-beam wheel's hub (within a few mm, the
   same frame) is that wheel's; the shape snapshot goes with the draw command.
3. Shader: for a vertex at distance rho from the axle and angle beta from the road (the road's
   direction in the mesh's frame = the world matrix's inverse times down), weight
   `w = smoothstep(0.62 r, 0.95 r, rho)` (the rim, inside 0.62 r, does not move); flatten
   `rho' = rho - w max(0, rho - (r - delta) / cos beta)` near the road; the sidewall bulges out
   by `0.3 delta w (1 - w) 4` on both faces; the tread moves sideways and along by the ring's
   displacement at beta, times w. `nodebeam_visual_scale` to exaggerate it while checking.
4. Check it with the F1 camera that sits beside the wheel.
- The squeal for the AI racers (needs their position for the 3D placement).
- Mz into the force feedback (the FFB uses the lateral force with the caster trail now).
