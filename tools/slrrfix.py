#!/usr/bin/env python3
"""
Work out the exact Tyre.java field changes that give SLRR's tyres a real
breakaway, without changing how much grip they have.

The trap: C does two jobs at once. It sets the sliding/peak ratio, AND it caps
the peak itself, because the peak of sin(C*atan(phi)) over phi is

    sin(C*pi/2)   when C < 1      (the curve never reaches sin = 1)
    1.0           when C >= 1     (it does)

So raising C past 1 raises peak grip as a side effect. With the shipped
C = 0.342 the cap is sin(0.342*pi/2) = 0.512, so the tyres are running at half
the grip their D term asks for. Raise C alone and grip nearly doubles.

The fix is therefore a PAIR: raise slic_mul to get C above 1, and scale the
friction chain down by the same factor you just gained.
"""
import math

# Tyre.java field initialisers, as shipped
slic_mul_shipped = 0.6
fric_mul_shipped = 1.4
FRICTION_MULT = 0.8          # MethanolFuel's WheelFrictionMult, applied per step
CPW = 160.0                  # contact patch width, mm, from TyreCalculations
patch = 0.5 + 0.5 * (CPW / 250.0)

# SetupRubber, per compound: rubber_rigidity and the raw sliction
COMPOUNDS = [
    ("street (hard)",     1.000, 0.695),
    ("sport (medium)",    0.900, 0.740),
    ("supersport (soft)", 0.750, 0.760),
    ("drag radial",       0.550, 0.720),
]

# target sliding/peak ratio per compound, from the real Racer data
#   racing slick 0.73, touring 0.69, drift 0.92, drag 0.97
TARGET_SLIDE = {
    "street (hard)":     0.89,
    "sport (medium)":    0.84,
    "supersport (soft)": 0.76,
    "drag radial":       0.95,
}
# target peak mu, from the measured anchors
TARGET_MU = {
    "street (hard)":     0.96,   # SAE 870421
    "sport (medium)":    1.10,   # MF5.2 205/60R15
    "supersport (soft)": 1.40,   # between semi-slick and slick
    "drag radial":       1.05,   # lateral; longitudinal is far higher
}


def solve_C(slide):
    """Invert sin(C*pi/2) = slide on (1, 2), so the curve actually peaks."""
    lo, hi = 1.0001, 1.9999
    for _ in range(90):
        mid = (lo + hi) / 2
        if math.sin(mid * math.pi / 2) > slide:
            lo = mid
        else:
            hi = mid
    return (lo + hi) / 2


def peak_cap(C):
    """Largest achievable sin(C*atan(phi)) as phi grows. atan(phi) tends to
    pi/2, so the argument tends to C*pi/2: below C = 1 the sine never reaches
    its own maximum and the peak is capped at sin(C*pi/2)."""
    return 1.0 if C >= 1.0 else math.sin(C * math.pi / 2)


def slide_ratio(C):
    """Asymptotic force as a fraction of the PEAK force. These are different
    quantities and conflating them is easy: below C = 1 the curve is monotonic,
    so the asymptote IS the peak and the ratio is exactly 1 - no breakaway."""
    return math.sin(C * math.pi / 2) / peak_cap(C) if C >= 1.0 else 1.0


print("=== what the shipped values produce ===\n")
print("'cap' is how much of the D term the curve can actually reach.")
print("'slide/peak' of 1.000 means the force never falls: no breakaway.\n")
print("%-20s %-8s %-8s %-9s %-9s %s"
      % ("compound", "C", "cap", "D0", "peak mu", "slide/peak"))
for name, rig, slic in COMPOUNDS:
    friction = 1.0 / rig
    friction = (1.3 + (friction - 1.0) * 0.35) * 1.15        # the compression line
    insider_friction = friction * patch * fric_mul_shipped
    D0 = insider_friction * FRICTION_MULT
    C = slic * slic_mul_shipped * patch
    cap = peak_cap(C)
    print("%-20s %-8.3f %-8.3f %-9.3f %-9.3f %.3f"
          % (name, C, cap, D0, D0 * cap, slide_ratio(C)))

print("\n=== the paired change ===")
print("For each compound: slic_mul raises C past 1 so the curve peaks and falls,")
print("and fric_mul comes down by the grip that raising C just handed you.\n")
print("%-20s %-11s %-11s %-9s %-9s %s"
      % ("compound", "slic_mul", "fric_mul", "new C", "new mu", "slide/peak"))
rows = []
for name, rig, slic in COMPOUNDS:
    slide = TARGET_SLIDE[name]
    C_want = solve_C(slide)
    # C = slic * slic_mul * patch  ->  solve for slic_mul
    slic_mul = C_want / (slic * patch)
    # peak mu = D0 * cap, cap is now 1.0, and D0 = friction*patch*fric_mul*0.8
    friction = 1.0 / rig
    friction = (1.3 + (friction - 1.0) * 0.35) * 1.15
    fric_mul = TARGET_MU[name] / (friction * patch * FRICTION_MULT)
    D0 = friction * patch * fric_mul * FRICTION_MULT
    rows.append((name, slic_mul, fric_mul, C_want, D0 * peak_cap(C_want), slide))
    print("%-20s %-11.3f %-11.3f %-9.3f %-9.3f %.3f"
          % (name, slic_mul, fric_mul, C_want, D0 * peak_cap(C_want),
             slide_ratio(C_want)))

print("\nslic_mul and fric_mul are single fields in Tyre.java, but they are")
print("GLOBAL across compounds, so one value each cannot hit all four targets.")
print("Two ways to apply it:\n")
smin = min(r[1] for r in rows); smax = max(r[1] for r in rows)
fmin = min(r[2] for r in rows); fmax = max(r[2] for r in rows)
print("  A. One compromise pair. slic_mul in %.2f-%.2f, fric_mul in %.2f-%.2f;"
      % (smin, smax, fmin, fmax))
mid_s = sum(r[1] for r in rows) / len(rows)
mid_f = sum(r[2] for r in rows) / len(rows)
print("     the midpoints are slic_mul = %.2f, fric_mul = %.2f. Every compound"
      % (mid_s, mid_f))
print("     then peaks and falls, which is the behaviour change that matters,")
print("     with the per-compound spread slightly off target.")
print("     Results with that single pair:\n")
print("     %-20s %-9s %-9s %s" % ("compound", "C", "peak mu", "slide/peak"))
for name, rig, slic in COMPOUNDS:
    friction = 1.0 / rig
    friction = (1.3 + (friction - 1.0) * 0.35) * 1.15
    C = slic * mid_s * patch
    D0 = friction * patch * mid_f * FRICTION_MULT
    print("     %-20s %-9.3f %-9.3f %.3f"
          % (name, C, D0 * peak_cap(C), slide_ratio(C)))
print("\n  B. Move sliction and friction into SetupRubber per compound, which is")
print("     where rubber_rigidity already lives. More edits, exact targets, and")
print("     it also decouples grip from price and prestige.")

print("\n=== testing it live, no rebuild ===")
print("RawEdit reaches the .data block, so two of these are tunable from script")
print("while the game runs:")
print("   0x617FC8  WheelSilictionMult   scales C   (currently 1.0)")
print("   0x618710  WheelFrictionMult    scales D0  (currently 0.8)")
print("A WheelSilictionMult of %.2f lifts the shipped street C of %.3f to %.3f"
      % (1.30 / 0.342, 0.342, 1.30))
print("without touching a single script file. Pair it with a WheelFrictionMult")
print("of about %.2f to hold peak grip roughly where it is."
      % (0.8 * peak_cap(0.342) / 1.0))
