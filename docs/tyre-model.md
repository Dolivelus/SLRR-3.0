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

## Keyboard and controller (2026-12-17)

The model's tyre and suspension parts act on every car whatever drives it. Only the
steering-axis terms need a wheel (they are FFB). For keyboard/controller the host does the same
thing to the steering itself (steering.cpp, at the car's input 0x44E75B, only while no wheel is
bound): the front wheels drift toward the FFB's no-slip centre the more the input is let go
(weight `pad_align x steering help x (1 - 0.75 min(1, |input|/0.35)) x min(1, v/8 m/s)`,
followed over 60 ms). The in-game steering help slider scales it (car+0x70 bit 0x200 = help off
-> none); steering.cfg `pad_align` (default 1, 0 off). The engine's own steering help then acts
on the result as before.

## The AI (2026-12-17)

The AI drives the same cars through the same wheel step, so every tyre/suspension part applies
to it; the FFB and the pad help do not (player car only). Measured with `tyre_log`'s per-car
summaries over SLRRM quick races (`checks/aiq*.sh`, md_qr.args, 1000 Hz), sliding counted on
the engine's own slip (S > 0.25, mostly sideways), opponents random:

| run | AI speed avg | AI sliding | player sliding |
|---|---|---|---|
| model off (2 races) | 25-30 m/s | 4.0-4.3% | 1.6% |
| all on (4 races) | 8-10 m/s | 28-37% | 12-43% |
| all on, sidewall flex off | 29.7 m/s | 2.1% | 2.5-2.7% |
| all on, camber off | 29.2 m/s | 5.2% | 13% |

Sidewall flex was what made cars slide (a camber change did not move it).

### The fix (same day)

Two errors, both in how the lag went back into the step:
- the step's slip is `S = |(sin th, cos th * k)|` with `k = [ebp-4]` (the longitudinal state),
  and it splits the force as `Fy = F sin th / S`, `Fx = F cos th k / S`. The lag treated
  `S sin th` as the lateral slip and rebuilt th from it, which bent the longitudinal force too.
  Now the lag acts on `sin th`, and `k' = cos th k / cos th'` keeps the longitudinal part;
- th, S and k in the step's frame are also the engine's slip state (0x43BBD0 integrates th from
  wheel+0x150 each step; the step stores them after the split). They are now put back at the
  second 0x43BBD0 call, between the split and the store (`43bbd0=slipState`), so the lag only
  shapes this step's force.

After it (sliding now counted as the true lateral share, so not comparable with the table):

| run | AI speed avg | AI sliding | player sliding |
|---|---|---|---|
| model off | 23.5 m/s | 11.2% | 0.5% |
| all on, race A | 22.8 m/s | 19.9% | - |
| all on, race B | 30.1 m/s | 8.1% | 16.5% |

The AI is back at its pace and finishes in the usual time; sidewall flex is on again in SLRRM.
The scripted player (keyboard, full lock held) slides more with it; to be judged by driving.

## After Delo's first drive (R8 LMS, keyboard), 2026-12-17

Reported: odd behaviour revving on the spot with lock on; grip "on/off" (a sliding front still
turned the car); suspension reacting too sharply. Changes:

- **Tyre shape past the peak**: the source sets (Racer a-sets) hold their peak to 25-35 deg
  (C 1.2-1.3). fit_compounds.py now uses C >= 1.6: same peak mu and cornering stiffness, peak
  at 5-9 deg, 70-80 % of it at 25-40 deg. check_tyremod compares up to the real peak (5.9 %).
- **Sidewall flex only when rolling**: lag over the car's ground speed (its slowest wheel),
  faded in from 2 to 6 m/s. It used to run on each wheel's own spin, with a 1.5 m/s floor, so
  on the spot the fronts lagged ~0.3 s on top of the engine's low-speed slip state.
- **Damper behind the tyre**: the wheel has no mass of its own, so the shock acted straight on
  the ground. With the tyre spring in series its speed is low-passed over 2c/k_t (~15 ms).
- **Keyboard/controller help**: nothing while the input is held past 60 %; it only acts as the
  steering is let go. (The engine's steering help, its own slider, still turns for you.)

Quick races after it: AI 21-30 m/s and 4-16 % sliding (model off: 24 m/s, 18 %); the scripted
keyboard player 0.2 % sliding (was 16 %).

## Drift telemetry

`drift_log 1` in physics.cfg (or `tyre_log 1`) prints a `[drift]` line once a second for every
car that is sideways: its slip angle at the rear axle (the rear wheels' slip angle, averaged; the
rears are not steered, so this is the body's slip there), the peak in that second, the speed, and
what the add-on maps' drift scorer would award (slip >= 0.2 rad and v^2 >= 90, 60*slip*v^2/100
points a second), plus the running total for the drift. Compare it with the map's on-screen score.

The add-on maps' scorer itself (Edem Hill, Horse Thief Mile, Lienz, Mills Metropark, Nikko, Oran
Park South, Shinjuku, Track for Drifters, Tsukuba) was patched in SLRRM: the slip is now the angle
between the car's heading (from the engine's orientation, not a guessed yaw sign) and the way it
moved, and the points are scaled by the real frame time, so 1000 Hz physics or a different frame
rate scores the same per second.
