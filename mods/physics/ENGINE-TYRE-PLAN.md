# Deformable tyres in the SLRR 3.0 engine — plan

Decided 2026-12-10 (Delo): in the engine (slrr_vm), opt-in, all four parts —
sidewall flex / relaxation length, vertical tyre spring, camber + combined
slip, steering-axis FFB terms. The script mod (`mods/physics`) stays as it is
and keeps working with the switch off.

## Why hooks, not a rewrite of the wheel step

The whole wheel step is `Chassis_physWheelTick` (0x454500, ~18 KB of x87
code). The automatic Ghidra path rejected it (`src/native/gh/rejected.txt`:
"convert: register extraout_ST1") and both Magic Formula functions (0x43BA80,
0x43BB30: every call differs). A hand rewrite of 0x454500 is weeks of work
with a large verification surface. Everything needed is reachable from four
small native hooks instead, each a pass-through to the translation when the
switch is off, so the switch-off build stays bit-identical (deterministic runs
and `SLRR_VERIFY`).

Switch: `SLRR_TYRE=1` (env) / an options entry later. Per-wheel state lives
host-side, keyed by the wheel's address (the 0x2B4-byte wheel record).

## The hooks

| # | engine function | what it gives us | what the hook does |
|---|---|---|---|
| H1 | `Chassis_physWheelTick` 0x454500 `(type, instance, dt)` | dt, the instance, the wheel array (`instance+0x13E4`, stride 0x2B4, count `+0x1F40`) | thin wrapper: record dt and the instance, call the translation |
| H2 | `Chassis_pacejkaForceClamp` 0x43BA80, thiscall `ecx = wheel+0x1E8`, `(slip, Fz)` -> st0 | per wheel: the slip it is about to evaluate, the load, the 17 slots; the caller's frame holds the slip components (`[ebp-0xB4]`, `[ebp-0xB0]` in 0x454500) and the slip direction `[ebp-0x10]` | relaxation, camber, combined slip, load-dependent radius (below), then the force |
| H3 | `Input_setLogicalAxisForce` 0x54D7F0 `(axis, centre, strength)` | the FFB spring before it goes to the wheel | add steering-axis torque terms (below) |
| H4 | the wheel's spring constraint `setSpring`/`solve` (0x491F80 / 0x491100, GI-patched) | suspension rate, rest length | series tyre spring (below) |

## Physics rate and pressure (2026-12-12)

- The physics now runs at `physics_hz` (docs/physics-rate.md); 1000 Hz costs
  ~0.2 ms a step on Delo's PC. Deformation is built for that rate: the
  relaxation filter's explicit step `dt*v/sigma` stays below 1 up to
  v = sigma/dt = 500 m/s at 1 ms, so it needs no special integrator.
- **Tyre pressure drives the deformation**, through the game's own tyre model
  (`TyreCalculations.setVars`, which the garage pressure feeds):
  - `vstifrate` (kg/mm) is the vertical tyre stiffness, proportional to
    pressure (`(p/2.5) * loadIndex/(d/2 - rs)`): 205/55 R16 at 2.2 bar
    -> 21.6 kg/mm = 212 kN/m. That is k_t for the vertical spring.
  - the contact patch length `vcpl` changes with pressure and load.
  - lateral carcass stiffness k_y is taken proportional to pressure too
    (k_y0 set so sigma ~0.5 m at 4 kN and the tyre's optimal pressure), and
    `sigma = C_alpha(Fz) / k_y(p)`: soft tyres respond later.
  - the script mod's grip and stiffness already move with pressure.
- **Getting it to the engine:** `Tyre.SetInflation` (which runs on every
  pressure change) writes the wheel's address (`w.ptr`), pressure,
  `vstifrate`, contact patch length and width into a host mailbox through
  `RawEdit`; the host wraps RawEdit's setter natives and files the values per
  wheel. No new script native, and a game without the host just writes into
  an unused address.

## The models

**Sidewall flex (relaxation length).** Lateral force does not appear
instantly: the carcass has to deflect. First-order lag on the lateral slip
component, distance-based:

    d(alpha_eff)/dt = (|v_wheel| / sigma) * (alpha - alpha_eff)

sigma = relaxation length, ~0.3-0.6 m for road tyres, rising with load and
falling with pressure (sidewall stiffness). Evaluated in H2 with dt from H1.
Below ~1 m/s, blend to a damped spring on the carcass deflection so a parked
car does not creep (the classic low-speed problem of slip-based models).
This is the change people feel most: turn-in, weight transfer in S-bends,
the snap of a drift transition, and it smooths the FFB.

**Vertical tyre spring.** The tyre squashes: loaded radius
`r = r0 - Fz/k_t`, k_t ~ 200-300 kN/m for a road tyre, from the tyre's size
and pressure (TyreCalculations already computes a contact patch from
pressure). In series with the suspension spring, so the wheel rate becomes
`k_s*k_t/(k_s+k_t)` (H4), and the contact point moves with the radius.
Low-pass the radius over a few steps so it cannot feed back into the contact
solver as a jitter. Gives softer, more realistic kerb and bump response and
sidewall pressure that matters.

**Camber and combined slip.** The engine evaluates one force on the combined
slip magnitude and splits it by the slip direction (the call site around
0x45628A-0x456474: an isotropic friction circle). H2 replaces that with the
host's '94 code (`src/pacejka.cpp`: separate lateral and longitudinal curves,
camber terms, Mz, the similarity method for combined slip), in engine units.
Camber comes from the wheel's orientation, which `setYpr` writes at
wheel+0x90 and which the 104 suspension parts already set per part. The
script mod's per-compound fits carry over (they are fitted to the lateral
data, and the longitudinal b-sets are in the same `.tyre` files).

**Steering-axis FFB terms.** SLRR has no steering axis. H3 adds, per front
wheel, using what H2 recorded:

- mechanical trail: `T = Fy * (trail_caster + pneumatic trail from Mz)`,
  caster from the wheel orientation (pitch);
- kingpin jacking: `T = Fz * d * sin(KPI) * sin(steer)` — the self-centring a
  parked car has, which SLRR's spring centre cannot give at standstill;
- scrub radius: `T = Fx * scrub` — braking pull with uneven grip, torque steer.

The engine's FFB is a spring (centre + stiffness), so these become a shift
of the centre and a change of stiffness, not a separate force. KPI and scrub
are not in any SLRR part data; `setArm`/`setHub` (decoded, MrSir parts call
them) give pickup points to derive a steering axis from, with defaults
(KPI 12 deg, scrub 20 mm, caster from the part) where they are missing.

## Order of work

1. **H1 + H2 pass-through**, built into slrr_vm, `SLRR_TYRE` off ->
   deterministic runs pixel-identical, `SLRR_VERIFY` 0 differences.
2. **Relaxation length** (H2). Test: step-steer response time and the
   low-speed creep check in a scripted run; then a drive.
3. **Combined slip + camber** (H2 with pacejka.cpp). Test: friction-circle
   plots from a scripted brake-and-turn; camber sweep.
4. **Vertical tyre spring** (H2 radius + H4 rate). Test: ride frequency
   against the series-spring formula, kerb run, no contact jitter.
5. **Steering-axis FFB** (H3). Test on the wheel.

Each step lands behind the switch, with a scripted check, and is felt on
Delo's PXN V10 before the next.

## Facts this rests on (all from Slrr_GI.exe, 2026-12-10)

- tyre evaluator and per-step patches: `claude/physics-mod.md`
- FFB chain: `claude/force-feedback.md`
- `setYpr` 0x442090 -> rotation at wheel+0x90; `setInstantCenter` 0x441A80 ->
  wheel+0x27C/+0x288, read by the car step at 0x456916-0x456983
- the tyre call: 0x456357, `ecx = wheel+0x1E8`, pushes Fz then slip
- wheel+0x150 slip direction, +0x14C/+0x154 slip terms, +0x158 FFB Q
