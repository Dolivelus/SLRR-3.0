# The one-parameter handling fix

SLRR's tyres never break away. Not "they break away badly" — the lateral force
curve rises monotonically to an asymptote and **never falls**, on every
compound. There is no limit to drive past.

This is one coefficient, and it is testable live from script without rebuilding
anything.

## Why

The tyre model is a Magic Formula (Pacejka '94 longitudinal, recovered exactly
from `Slrr_GI.exe`). Its force term is

```
F = D * sin( C * atan( phi ) )
```

`atan(phi)` tends to `pi/2` as slip grows, so the sine's argument tends to
`C*pi/2`. That gives two regimes:

| | peak reaches | past the peak |
| --- | --- | --- |
| `C < 1` | only `sin(C*pi/2)` | **nothing: the curve is monotonic** |
| `C >= 1` | `1.0` | falls to `sin(C*pi/2)` |

Every shipped compound sits in the first row:

| compound | C | cap | peak mu | slide/peak |
| --- | --- | --- | --- | --- |
| street (hard) | 0.342 | 0.512 | 0.703 | **1.000** |
| sport (medium) | 0.364 | 0.541 | 0.765 | **1.000** |
| supersport (soft) | 0.374 | 0.554 | 0.829 | **1.000** |
| drag radial | 0.354 | 0.528 | 0.885 | **1.000** |

For comparison, real sets extracted from Racer cars:

```
0.53 - 0.75   racing slick     sharp, snappy
0.69          touring slick
0.92          D1 drift         holds grip deep into a slide
0.97          drag
1.00          SLRR             no breakaway at all
```

### Where C comes from

`Tyre.java`, in `SetInflation`:

```java
sliction         = 0.695 * slic_mul;                      // slic_mul = 0.6
insider_sliction = sliction * (0.5 + 0.5*(cpw/250.0));    // ~0.82 at 160 mm
w.setSliction( insider_sliction );                        // -> slot 0 = C
```

`0.695 * 0.6 * 0.82 = 0.342`. The `slic_mul = 0.6` field is what pushes it
under 1.

### The side effect that has to be paired

`C` does two jobs. Below 1 it also **caps the peak** at `sin(C*pi/2)`, so the
shipped tyres deliver only 51-55% of the grip their `D` term asks for. Raise
`C` past 1 and grip nearly doubles as a side effect.

That is almost certainly why this line exists at the end of `SetupRubber`:

```java
friction = (1.3 + (friction - 1.0) * 0.35) * 1.15;
```

It pushes friction up to 1.5-1.8 — roughly double what a tyre should have —
and compresses an 82% compound spread into 22% on the way. It is compensating
for the cap. Fix `C` and the line stops being necessary, the same way a correct
`b5` makes the `P15`/`P16` load-sensitivity patch unnecessary.

## The fix

Raise `slic_mul` to put `C` above 1, and bring `fric_mul` down by the grip that
raising `C` just handed you.

### Option A, two field edits

In `Tyre.java`:

```java
float slic_mul = 2.22;    // was 0.6
float fric_mul = 1.06;    // was 1.4
```

Result:

| compound | C | peak mu | slide/peak |
| --- | --- | --- | --- |
| street (hard) | 1.268 | 1.043 | 0.913 |
| sport (medium) | 1.350 | 1.075 | 0.853 |
| supersport (soft) | 1.386 | 1.137 | 0.822 |
| drag radial | 1.313 | 1.273 | 0.881 |

Every compound now peaks and falls. Both fields are global, so one pair cannot
hit per-compound targets exactly; the per-compound ideals are:

| compound | slic_mul | fric_mul | C | peak mu | slide/peak |
| --- | --- | --- | --- | --- | --- |
| street | 2.284 | 0.979 | 1.301 | 0.960 | 0.890 |
| sport | 2.250 | 1.089 | 1.365 | 1.100 | 0.840 |
| supersport | 2.327 | 1.310 | 1.450 | 1.400 | 0.760 |
| drag radial | 2.036 | 0.877 | 1.202 | 1.050 | 0.950 |

### Option B, the proper version

Move `sliction` and `friction` into `SetupRubber` per compound, where
`rubber_rigidity` already lives, and drop the compression line. More edits,
exact targets per compound, and it also decouples grip from price and prestige
— currently all three come off `rubber_rigidity`, so a grippier tyre is forced
to be more expensive and more prestigious.

## Test it live, with no rebuild at all

`RawEdit` reaches the `.data` block, and two of the entries scale exactly these
quantities:

| address | RawEdit name | scales | shipped |
| --- | --- | --- | --- |
| `0x617FC8` | `WheelSilictionMult` | C | 1.0 |
| `0x618710` | `WheelFrictionMult` | D0 | 0.8 |

```java
RawEdit.SetFloatOnRawAddress( RawEdit.Address_F_WheelSilictionMult, 3.80 );
RawEdit.SetFloatOnRawAddress( RawEdit.Address_F_WheelFrictionMult,  0.41 );
```

`3.80` lifts the street compound's `C` from 0.342 to 1.30; `0.41` holds peak
grip roughly where it is while the cap lifts from 0.512 to 1.0. Drive it, and
the tyres will let go.

Bind those two to keys and you can sweep `C` through 1.0 to 1.6 while driving,
which is the fastest way to find the value that feels right before committing
it to script.

## What to expect

- A limit that exists. Past peak slip the tyre loses grip, so the car steps out
  and can be caught.
- Lift-off and trail-braking behaviour, because load transfer now changes which
  axle is nearer its peak.
- Drift becomes possible rather than inevitable. `slide/peak` near 0.92 is what
  the D1 cars use; near 0.75 gives a snappier, racier car.
- Correspondingly less forgiveness. The shipped tyres cannot be overdriven,
  which is comfortable and also why nothing you do with the throttle matters
  much.
