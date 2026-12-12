# The physics rate

The original runs its physics at 50 Hz. SLRR 3.0 can run it at any rate from 25 to
2000 Hz: `physics.cfg` in the game folder,

    physics_hz 1000

or `SLRR_PHYSICS_HZ=1000`. Without either, the engine's own 0.02 s is kept bit for bit,
so deterministic runs are unchanged.

## How

- `Physics_InitWorld` (0x4A5580) stores the world's longest step, 0.02 s, at world+8
  (and the last step's dt at +0xC, which the world step rewrites each time).
- The game loop (0x428450) cuts each frame's time into steps no longer than world+8,
  carrying the remainder (half the remainder when it is under two steps), and calls the
  world step (0x4A5190) for each; between steps it runs the per-step object updates
  (0x427160, 0x4277F0). So world+8 alone sets the rate.
- `src/physics_rate.cpp`: `physWorldInit` runs the decompiled constructor (`gh_4a5580`)
  and stores 1/physics_hz; `physWorldStep` times the world step. Both are listed in
  `tools/natives.txt`.

## The [physics] line

Every 5 s of real time:

    [physics] 1000 Hz: 3851 steps/s, 0.191 ms a step, 74% of real time, simulated 3.85 s per real s

`ms a step` is what decides whether a rate is affordable: in real time the physics takes
`physics_hz x ms a step / 1000` of a core. On a frame clock (`SLRR_FRAME_MS`, the test
runner) the run goes faster than real time, so the share of real time there says nothing.

## Measured (2026-12-12, Delo's PC, scripted city drive, `drive_script.args`)

| rate | cost a step while driving | in real time |
|---|---|---|
| 50 Hz | 0.33-0.38 ms | ~2 % of a core |
| 500 Hz | 0.14-0.25 ms | ~10 % |
| 1000 Hz | 0.19-0.24 ms | ~20 % |

Shorter steps cost less each (fewer collision passes). All three ran the 4,800-frame
drive to the end without an error.

## Things that may notice

Anything the engine does per step rather than per second runs that much more often.
None found so far (the car's simulation, the integrator, the steering help's
rate limit and the force feedback's 20 ms gate all use time), but handling at 1000 Hz
needs driving to judge.
