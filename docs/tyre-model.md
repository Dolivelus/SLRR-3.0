# Tyre deformation and suspension in the engine (2026-12-17)

`src/tyre_model.cpp`, switched part by part in `physics.cfg` (all off by default; `SLRR_TYRE=0`
turns everything off). Off, each hook passes straight through to the translation.

## Hooks

| engine | what the hook sees | what it does |
|---|---|---|
| tyre evaluator 0x43BA80 (`natives.txt 43ba80=tyreForce`) | wheel = esi = ecx-0x1E8, car = ebx (wheels: array at `[car+0x13E4]`, stride 0x2B4), dt `[ebp+0xC]`, combined slip `[ebp-0x14]`, its direction `[ebp-0x10]` (sin = lateral), Fz `[esp+8]`, stiffness before load scaling `[ebp-0xEC]` | sidewall flex, camber; records the force split for the FFB |
| wheel spring solve 0x491100 (`491100=wheelSpring`) | constraint (wheel+0x30): rate +0x44, bound/rebound +0x48/+0x4C, rest/max/min +0x34/+0x38/+0x3C, last length +0xD8, closing speed +0xE0 (>0 opening) | motion ratio, tyre spring in series, bump rubbers, two-stage damper: coefficients for this step only, put back after |
| `steer::output()` | the host FFB's tyre term | caster trail, kingpin jacking, scrub radius (`tyre::ffbAxis`) |

The lifted code's `call` leaves no return address on the stack, so the wheel step's evaluator
call is told apart by its registers (esi = the wheel of ebx's wheel array), and nothing is read
through a register before that arithmetic check passes (reading through a non-pointer crashed).

## Mailboxes (scripts -> host)

Memory the game never uses (0x62A800-0x62B2FF: zero in Slrr_GI.exe, no reference anywhere):

- `0x62A80C` index, `0x62A810+16i`: {stiffness (key: wheel slot 4), pressure bar, vertical
  stiffness N/m}. Written by `Tyre.pmMailbox` after `setStiffness`; k_t = TyreCalculations
  `vstifrate` x 9810 at the current pressure (205/55 R16-ish at 2.0 bar: 264 kN/m in a drive).
- `0x62A908` index, `0x62A910+16i`: {side*VICx (key: wheel+0x27C), camber roll rad (key: from
  the wheel rotation), caster deg}. Written by MrSir's front struts.

Wheel rotation (setYpr 0x442090 -> 0x54ECD0 at wheel+0x90, rows 0x10 apart):
`[+0x10] = sin(roll)cos(pitch)`, `[+0x14] = cos(roll)cos(pitch)`, `[+0x18] = -sin(pitch)`.
roll = side x camber (SD_LEFT +1, SD_RIGHT -1); the side comes from the sign of the instant
centre's x (side x VICx), else the wheel index (even = left).

## Models

- **Sidewall flex**: `lat_eff += min(1, dt (|spin r| + 1.5) / sigma) (lat - lat_eff)`;
  sigma = 0.45 m x (0.6 + 0.4 Fz/4 kN, at most 2x) x sqrt(2.2 bar / p). The combined slip and
  its direction are rebuilt and written back, so the split and the FFB use them.
- **Camber**: lean toward the turn's centre = +-static camber (outer +, inner -) less roll
  (body_roll_deg x 2 x the axle's load transfer); lateral grip 1 + gain u (2 - u), u =
  lean/optimum (floor 0.8); longitudinal 1 - 0.004 camber^2.
- **Tyre spring**: k = k_s k_t / (k_s + k_t) (k_s after motion ratio^2).
- **Bump rubbers**: over the last bump_stop_length before min length,
  F = rate x k x len x x^2 (1 + 2x), as an addition to k for the step.
- **Two-stage damper**: past the knee speed, the slope is the high-speed fraction.
- **Steering axis**: trail = 0.3 tan(caster) x front Fy; jacking = Fz 0.04 sin(KPI) |sin steer|
  toward the centre; scrub = (Fx left - Fx right) x scrub. Units: front Fz x 5 cm = 1. Which way
  Fy pulls is learned from the tyre term while cornering.

## First drive (SLRRM, 1000 Hz, drive_script.args, everything on)

Runs to the end, no crash. The player's car is found (same address as `[steer]`). Pressure ring
matched (k_t 264 kN/m, 2.0 bar); spring 40.5 kN/m -> 35.1 in series; bump rubber 40 -> 94
kN/m 4 mm from the stop; knee cut rebound past 0.13 m/s.

**Found on the way:** the first run's only logged spring (rear left) had 54/54 N/(m/s), the
spring's own 0.001 x rate. Spring.java now sets damping only when no shock is fitted. After that
the front shows the shock (2340/4095, the mod's rebound); the rear of that car still shows 54,
so it most likely has no rear shocks fitted. To check in the garage.

Not yet felt on a wheel: everything here is a first value.
