# Clutch and differential (2026-12-31)

`src/drivetrain.cpp`, two patch points in the car step (tools/lift_patches.txt: 0x45594E, 0x4555E3).
What the game does is in docs/engine-and-suspension-survey.md.

## Clutch: `clutch_limit 1`

The game locks the crank and the driven wheels to their common speed in one step whenever the
pedal is up, so its clutch never slips on torque. Now the engagement is held to what the clutch
can pass: the crank's change `I_e |V - w_e'| e k` (an impulse in the step's own torque units:
the crank gets `sum / I_e` a step) may not pass `C = clutch_capacity x the engine's peak`
(default 1.4, a street clutch; 1.2 slips readily, 2+ is a race clutch). Dump it at 6000 rpm and it
slips, then bites; a tired or small clutch behind a big engine slips in top gear.

## Differential: `diff_model original|open|locked|lsd|torsen`

The game pulls each driven wheel toward the driven wheels' mean spin by a viscous factor
(`d min(1, |d| c dt diff_lock)`), the transmission's `diff_lock` its strength. In its place, the
pull is what the diff's lock torque J passes this step, `min(1, J / (I_w |d|))`:

| model | J |
|---|---|
| `original` | the game's own |
| `open` | 0 (the wheel with less grip spins) |
| `locked` | everything (both turn together) |
| `lsd` | preload + 2 diff_lock T_in on power, x `lsd_decel` off it (0 = 1-way, 0.5 = 1.5-way, 1 = 2-way); diff_lock 1 locks, 0 opens |
| `torsen` | (TBR - 1)/(TBR + 1) T_in, TBR = 1 + 4 diff_lock (no preload) |

T_in is the engine's torque now times the overall ratio; `lsd_preload` is a share of the engine's
peak (default 0.04). The transmissions' own diff_lock (tunable in the garage, 0.15-0.4 on most)
keeps its meaning: more lock.

`drivetrain_log 1` logs clutch slips. `SLRR_DRIVETRAIN=0` turns it all off.
