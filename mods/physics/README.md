# SLRR 3.0 physics mod — real tyres

The tyre model in SLRR is Pacejka's Magic Formula, and the game's tyres are set
up so that it can never do the one thing it is for: **let go**. Every compound
has a shape factor C of about 0.35, and below C = 1 the curve has no peak: more
slip always gives more force, up to the limit, and the limit is only reached at
40° of slip. No tyre ever breaks away, and the low C also caps grip at about
half of what the friction value asks for, which the scripts then make up with
a friction boost.

This mod sets the engine's own tyre parameters per compound from **real tyre
data**:

| compound | source | peak mu (2 / 4 / 6 kN) | after the peak |
|---|---|---|---|
| street (hard) | SAE 870421, measured passenger radial | 0.98 / 0.93 / 0.89 | falls to 92–96 % |
| sport (medium) | D1GP drift cars (road-legal tyres), mean of four | 1.27 / 1.20 / 1.13 | 93–97 % |
| supersport (soft) | touring-car tyre, Alfa Romeo 155 | 1.64 / 1.56 / 1.48 | 74–80 % — it bites |
| drag radial | drag radial, Fiat Punto GT dragster rear | 1.09 / 1.02 / 0.95 | 98–99 % |

Stock, for comparison: 0.71 / 0.77 / 0.83 / 0.89 peak mu, never falling.

What still works as before: tyre width and pressure (pressure changes
cornering stiffness by the same 4 % per 0.4 bar it did), wear, prices, names,
the tuning menu, save games.

## Force feedback

SLRR's wheel force is a spring centred where the front tyres point along the
direction of travel (that part is good: in a slide the wheel counter-steers
itself). Its stiffness comes from a hidden aligning-torque curve that is so
steep the engine's ±1 clamp maxes it out at about 0.01° of slip: the wheel is
equally heavy at every speed, every load and every slip angle, and never goes
light when the front tyres run out of grip.

The mod replaces that curve with one fitted to the measured aligning torque of
the SAE 870421 tyre:

| front load | torque peaks at (mod) | measured | stock |
|---|---|---|---|
| 2 kN | 1.8° | 2.0° | keeps rising to ~39° |
| 4 kN | 2.5° | 3.0° | |
| 6 kN | 4.2° | 3.7° | |

So the wheel loads up as you turn in, peaks around 2–4° of slip, and goes
light past that, before the tyres reach their grip limit — the understeer
warning a real car gives. It also gets heavier with load (braking into a
corner, a heavy front) and lighter when the front unloads (crests, lift-off).
Strength reaches full scale at about 4 kN on a front wheel; the in-game
"real FFB strength" slider still sets the overall level.

With a real force-feedback wheel, set **emulated FFB strength to 0**: it bends
the steering value itself toward the same spring centre, so the car steers
differently from where your wheel is (it is meant for pads and keyboards).

## Suspension

Shock absorbers (every shock in the game, MrSir's included):

- **Rebound is now stronger than bound**, as on a real damper. The game had it at
  0.45-0.8x bound (oil / gas / gas-oil); it is now 1.3x / 1.75x / 2.3x. Bound damping,
  the number on the part and the tuning slider, is unchanged. This is the "pogo" after
  bumps and kerbs: the wheel came back up almost undamped.
- **Cancelling a shock tuning session no longer zeroes the rebound.** The game backed the
  values up as whole numbers, so cancel restored rebound as 0 (and every confirm cost game
  time even with nothing changed). Cars saved with a zero rebound get the factory value back.
- The rebound slider's range now contains the factory value.
- Old saves are rescaled to the new rebound scale on load; the saves the mod writes are
  version 3.

MrSir's struts and trailing arms:

- **Camber, toe and spacer cancel properly.** Same whole-number backup bug: cancel cut
  camber to whole degrees.
- **Caster** on the front struts: 0-10 degrees in 0.5 steps, default 5. It is saved with
  the car (older saves get the default). Today it is stored and shown only; the engine
  tyre work in progress (trail and camber gain with steering) is what will use it.

## Install

For **SLRR 3.0** (`slrr_vm --engine`) on the install it was built for
(MethanolFuel / Miran Wichur build 606 with `Slrr_GI.exe`).

1. Unzip `SLRR3-Physics` into your SLRR folder (so you have
   `SLRR\SLRR3-Physics\install.bat`).
2. Run `install.bat`.

`uninstall.bat` puts the original files back; `status.bat` says what is
installed. The mod replaces two files, `Tyre.class` and the `Tyre.java` beside
it (otherwise the options screen's *compile all* would rebuild the stock
class). It checks both are exactly the originals first and refuses to touch
them if another mod has changed them (`-Force` overrides, still with a
backup). Originals are kept in `SLRR\SLRR3-Physics-backup\`.

Garage cars pick the new tyres up when their tyres are next set up (fitting,
the tuning menu, or loading the car).

## Things to know

- **More grip than stock.** Real tyres grip 1.3–1.9 times what the stock
  setup delivers. One knob scales all of it: `pm_grip_scale` in `Tyre.java`
  (1.0 = the real data).
- **Asphalt is taken as friction 1.0.** The engine multiplies grip by the
  surface's friction, which is not in any text data; if asphalt is not 1.0,
  `pm_grip_scale` is the correction.
- **One curve, both directions.** The engine uses the same parameter block for
  cornering and for traction/braking. It is fitted to the cornering data
  (that is where handling lives), so under power the tyre reaches its peak at
  a larger slip ratio than a real tyre would.
- The supersport tyre is the real touring-car data: it falls to 75 % past the
  peak. That is the "racing tyre" feel, and the one to tune first if it is too
  sharp (lower `pm_C` towards 1.35).

## How it was made (for modders)

- The tyre evaluator was read off `Slrr_GI.exe` (0x43BA80, and the per-step
  patches around its call at 0x456357). Per wheel and step:
  `C = P0`, `D0 = P1·Fz + P2` (P2 rebuilt as friction × surface × 0.8),
  stiffness `Fz·(P3·Fz + 0.7·P4)·e^(−P5·Fz)` with P4 first scaled by
  `(P15+P16)/(Fz+P16)` when `P16 > 0`, curvature `E = P6·Fz² + P7·Fz + P8`.
- `tools/fit_compounds.py` fits those slots to each real '94 a-set: peak and
  its load sensitivity exactly, stiffness and curvature by least squares.
  Worst force error over 1–7 kN and 0–15°: 2.5 % of peak.
- `slrr_vm <game> --tyremod` runs the compiled `Tyre.class` through the wheel
  natives and prints what reaches the wheel; `tools/check_tyremod.py` evaluates
  that with the engine's formula against the real tyres (1.6 % worst).
- `tools/fit_ffb.py` fits the force-feedback curve (a global block at
  0x60E0B0 read only by the FFB code; Tyre writes it through RawEdit) so that
  spring strength × slip angle follows the measured aligning moment.
- `tools/build_mod.py` checks the shipped `Tyre.java` compiles to the shipped
  class byte for byte, compiles the patched one, runs the check, and builds
  this folder.

Suspension geometry and spring/shock damping were looked at and need no
change in this build: 104 of its 113 suspension parts set their own camber,
toe and instant centres (read by the engine's car step), and a fitted shock
absorber's damping always wins over the spring's, because Chassis updates the
spring first. The commented-out `Chassis.UpdateCamber` should stay off: it
would replace every part's geometry with one car's.
