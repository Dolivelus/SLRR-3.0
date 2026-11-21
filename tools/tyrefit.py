#!/usr/bin/env python3
"""
Design a tyre by its measurable properties and solve for the Pacejka '94
coefficients that produce them.

Authoring coefficients directly is hopeless: they interact, and nobody knows
what a3 = 1632 feels like. What a tyre engineer or a modder actually knows is
peak grip, the slip angle it peaks at, cornering stiffness, how much grip is
left once sliding, and how much grip is lost as load rises. This solves for the
coefficients from those.

Units are the published-table convention throughout: Fz in kN, slip angle in
degrees, slip ratio in percent.
"""
import math, sys


def magic(B, C, D, E, Sv, x):
    Bx = B * x
    phi = Bx - E * (Bx - math.atan(Bx))
    return D * math.sin(C * math.atan(phi)) + Sv


def lateral(a, Fz, alpha, gamma=0.0):
    D = Fz * (a[1]*Fz + a[2]) * (1 - a[15]*gamma*gamma)
    if D == 0: return 0.0
    C = a[0]
    BCD = a[3]*math.sin(2*math.atan(Fz/(a[4] if a[4] else 1e-6)))*(1 - a[5]*abs(gamma))
    B = BCD/(C*D)
    Sh = a[8]*Fz + a[9] + a[10]*gamma
    Sv = a[11]*Fz + a[12] + (a[13]*Fz + a[14])*gamma*Fz
    E = (a[6]*Fz + a[7])*(1 - (a[16]*gamma + a[17])*(1 if alpha+Sh >= 0 else -1))
    return magic(B, C, D, E, Sv, alpha + Sh)


def longitudinal(b, Fz, kappa):
    D = Fz*(b[1]*Fz + b[2])
    if D == 0: return 0.0
    C = b[0]
    BCD = (b[3]*Fz*Fz + b[4]*Fz)*math.exp(-b[5]*Fz)
    B = BCD/(C*D)
    Sh = b[9]*Fz + b[10]
    Sv = b[11]*Fz + b[12]
    E = (b[6]*Fz*Fz + b[7]*Fz + b[8])*(1 - b[13]*(1 if kappa+Sh >= 0 else -1))
    return magic(B, C, D, E, Sv, kappa + Sh)


def tail_ratio(C):
    """Force at large slip as a fraction of the peak, = sin(C*pi/2) for C>1."""
    return math.sin(C*math.pi/2)


def solve_C(tail):
    """Choose C so the sliding force is `tail` times the peak. C must exceed 1
    for the curve to peak at all, so this inverts sin(C*pi/2) on (1, 2)."""
    lo, hi = 1.0001, 1.999
    for _ in range(80):
        mid = (lo+hi)/2
        if tail_ratio(mid) > tail: lo = mid
        else: hi = mid
    return (lo+hi)/2


def fit_lateral(mu_ref, Fz_ref_kN, peak_deg, stiffness_N_per_deg, tail,
                mu_load_sens, E_shape=-0.4, camber_stiff=0.010,
                camber_peak=0.0, a4_ratio=1.63):
    """
    mu_ref            peak force / Fz at the reference load
    Fz_ref_kN         that reference load, kN
    peak_deg          slip angle of the peak, degrees
    stiffness_N_per_deg  cornering stiffness at the reference load
    tail              sliding force as a fraction of peak (0.6-0.95 typical)
    mu_load_sens      fractional mu loss per kN above the reference load
    """
    a = [0.0]*18
    a[0] = solve_C(tail)
    # D = Fz(a1 Fz + a2): pick a1 for load sensitivity, a2 to hit mu at Fz_ref
    a[1] = -mu_load_sens
    a[2] = mu_ref*1000.0 - a[1]*Fz_ref_kN
    # BCD = a3 sin(2 atan(Fz/a4)): a4 sets where stiffness saturates with load.
    # 1.63x nominal comes from converting the TTC FSAE slick MF6.1 fit, where
    # PKY2*FNOMIN put saturation at 4.47 kN against a 2.75 kN nominal load.
    a[4] = Fz_ref_kN*a4_ratio
    a[3] = stiffness_N_per_deg/math.sin(2*math.atan(Fz_ref_kN/a[4]))
    a[7] = E_shape
    a[5] = camber_stiff
    a[15] = camber_peak
    # place the peak: scale a3 until the measured peak lands on peak_deg
    for _ in range(200):
        best, at = -1e30, 0.0
        s = 0.0
        while s <= 40.0:
            f = lateral(a, Fz_ref_kN, s)
            if f > best: best, at = f, s
            s += 0.02
        if abs(at - peak_deg) < 0.02: break
        a[3] *= (1.0 + 0.25*(at - peak_deg)/max(peak_deg, 0.5))
    return a


def fit_longitudinal(mu_ref, Fz_ref_kN, peak_pct, slip_stiffness, tail,
                     mu_load_sens, E_shape=-0.3, load_decay=0.0):
    b = [0.0]*14
    b[0] = solve_C(tail)
    b[1] = -mu_load_sens
    b[2] = mu_ref*1000.0 - b[1]*Fz_ref_kN
    b[5] = load_decay
    b[4] = slip_stiffness/Fz_ref_kN if Fz_ref_kN else slip_stiffness
    b[8] = E_shape
    for _ in range(200):
        best, at = -1e30, 0.0
        s = 0.0
        while s <= 80.0:
            f = longitudinal(b, Fz_ref_kN, s)
            if f > best: best, at = f, s
            s += 0.05
        if abs(at - peak_pct) < 0.05: break
        b[4] *= (1.0 + 0.25*(at - peak_pct)/max(peak_pct, 0.5))
    return b


def measure(a, b, Fz_kN):
    best, at = -1e30, 0.0
    s = 0.0
    while s <= 40.0:
        f = lateral(a, Fz_kN, s)
        if f > best: best, at = f, s
        s += 0.01
    asym = lateral(a, Fz_kN, 90.0)
    k = (lateral(a, Fz_kN, 0.05) - lateral(a, Fz_kN, -0.05))/0.1
    bx, bat = -1e30, 0.0
    s = 0.0
    while s <= 80.0:
        f = longitudinal(b, Fz_kN, s)
        if f > bx: bx, bat = f, s
        s += 0.02
    return dict(peak_mu=best/(Fz_kN*1000), peak_deg=at,
                tail_frac=asym/best if best else 0, stiff=k,
                long_mu=bx/(Fz_kN*1000), long_pct=bat,
                falls=best > asym*1.01)


# ---- the compound ladder, anchored on measured data ---------------------
#
# mu and load sensitivity come from measured sets where they exist:
#   street  a1 = -22.1, a2 = 1011   Bakker/Nyborg/Pacejka, SAE 870421 (measured)
#   sport   a1 = -26,   a2 ~ 1200   TNO MF5.2 205/60R15 converted (provenance
#                                   unverified: obtained via a forum repost)
#   slick   a2 ~ 1700                Genta textbook set, not a measured fit
# semi-slick and drag-radial mu are reasoned estimates: no published '94 set
# for either category was found.
#
# C is held in 1.28..1.50 so the asymptote ratio sin(C*pi/2) lands in the
# 0.75..0.90 band published practice uses. The MF5.2 fit's Cy of 2.13 is
# deliberately NOT copied: above C = 2 the asymptote goes negative and the
# curve only stays positive through careful E work.
#
# a4 is held near 2x the reference load so stiffness rises and saturates
# across the operating range. SAE 870421's published a4 of 1.82 kN puts the
# stiffness peak below almost the whole range, which makes stiffness FALL with
# load; that reads as a transcription problem in the secondary source rather
# than a property of the tyre.
# Targets anchored on real sets wherever one exists. "slide" is the sliding
# force as a fraction of the peak, which is sin(C*pi/2) and therefore sets the
# shape factor directly. It turns out to be the handling-character dial:
#
#   racing slick   0.53-0.75   sharp falloff, snappy, punishing
#   touring slick  0.69
#   D1 drift       0.92        keeps grip deep into a slide: sustainable
#   drag           0.97        almost no falloff
#   SLRR shipped   1.00        no breakaway at all, which is the bug
#
# Feeding those measured ratios back through solve_C reproduces the authors'
# own a0 values to within a few percent, which is a good sign the inversion is
# right: 0.73 -> 1.479 against the Ferraris' 1.50-1.52, 0.69 -> 1.516 against
# the Alfa's 1.55, 0.92 -> 1.256 against the D1 cars' 1.30.
COMPOUNDS = [
    # key, label, mu, peak deg, stiffness N/deg, slide, mu loss/kN, long mu, long peak %
    # street + sport stay on the measured road-tyre anchors
    ("street_hard",  "Hard compound street tyre",
     0.96, 8.0,  1000.0, 0.89, 22.1, 1.10, 11.0),      # SAE 870421
    ("sport_medium", "Medium compound sport tyre",
     1.10, 7.0,  1250.0, 0.86, 26.0, 1.22, 10.0),      # MF5.2 205/60R15
    ("semi_slick",   "Semi-slick / R-compound",
     1.35, 6.5,  1600.0, 0.78, 35.0, 1.45,  9.5),
    # touring: Alfa Romeo 155, Racer
    ("touring_slick","Touring car slick",
     1.53, 5.8,  2700.0, 0.69, 40.0, 1.48,  9.0),
    # racing slick: mean of Ferrari 333SP / F189 / F2002, Racer
    ("racing_slick", "Racing slick",
     1.80, 7.8,  2060.0, 0.73, 45.0, 1.85,  9.0),
    # drift: D1 Grand Prix pack, Racer. The late peak and very high slide
    # fraction are the point: the tyre is driven past peak continuously.
    ("drift",        "Drift tyre (D1-style)",
     1.20, 11.0, 1515.0, 0.92, 35.0, 1.25, 11.0),
    # drag radial: shape from the Punto Dragger and Dragster, with the
    # unphysical extremes pulled back. Longitudinal far above lateral.
    ("drag_radial",  "Drag radial",
     1.05, 12.0,  900.0, 0.96, 30.0, 1.75, 20.0),
    # winter: no published or sim set found; estimate from category ranges.
    ("winter",       "Winter tyre (dry pavement)",
     0.85, 11.0,  650.0, 0.93, 18.0, 0.95, 14.0),
]

Fz_REF = 4.0   # kN


# The only measured Mz set available is SAE 870421's. Its shape is reused and
# its peak terms scaled by the compound's mu ratio, since pneumatic trail
# scales with the force the patch carries. This is an approximation, labelled
# as one: no per-compound measured c-set was found.
SAE_MZ = {0: 2.40, 1: -2.72, 2: -2.28, 3: -1.86, 4: -2.73, 5: 0.110,
          6: 0.0, 7: -0.070, 8: 0.643, 9: -4.04}
SAE_MU = 0.96


def aligning(c, Fz, alpha, gamma=0.0):
    D = c[1]*Fz*Fz + c[2]*Fz
    if D == 0: return 0.0
    C = c[0]
    BCD = (c[3]*Fz*Fz + c[4]*Fz)*(1 - c[6]*abs(gamma))*math.exp(-c[5]*Fz)
    B = BCD/(C*D + 1e-4)
    Sh = c[11]*gamma + c[12]*Fz + c[13]
    Sv = (c[14]*Fz*Fz + c[15]*Fz)*gamma + c[16]*Fz + c[17]
    E = (c[7]*Fz*Fz + c[8]*Fz + c[9])*(1 - c[10]*abs(gamma))
    return magic(B, C, D, min(E, 1.0), Sv, alpha + Sh)


def mz_set(mu_ref, a, Fz_ref, target_ratio=0.35):
    """SAE 870421's Mz shape, peak terms scaled by the mu ratio, and the
    stiffness terms solved so peak Mz lands at `target_ratio` of the peak-Fy
    slip angle.

    The usual guidance is "about half". Fifteen real Racer sets disagree: they
    run 0.22-0.41 (race cars 0.28-0.41, drift cars 0.22-0.25), and none reaches
    0.5. 0.35 splits the race-car range, so that is the default here."""
    c = [0.0]*21
    k = mu_ref / SAE_MU
    for i, v in SAE_MZ.items():
        c[i] = v * (k if i in (1, 2) else 1.0)
    # where does Fy peak?
    best, fy_at = -1e30, 0.0
    s = 0.0
    while s <= 40.0:
        f = lateral(a, Fz_ref, s)
        if f > best: best, fy_at = f, s
        s += 0.01
    want = fy_at * target_ratio
    # scale c3/c4 together until peak |Mz| lands on `want`
    for _ in range(300):
        mz, at = 0.0, 0.0
        s = 0.01
        while s <= 40.0:
            v = aligning(c, Fz_ref, s)
            if abs(v) > abs(mz): mz, at = v, s
            s += 0.01
        if at <= 0 or abs(at - want) < 0.02: break
        f = 1.0 + 0.3*(at - want)/max(want, 0.5)
        c[3] *= f; c[4] *= f
    return c


def emit(key, label, a, b, limits, c=None):
    L = ["# %s" % label,
         "# Generated by tools/tyrefit.py from target properties, not hand-tuned.",
         "# Units: Pacejka '94 published-table convention.",
         "#   Fz in kN, slip angle in degrees, slip ratio in percent, camber in degrees.",
         "",
         "[tyre]",
         "name  = %s" % label,
         "units = pacejka94",
         "",
         "[lateral]"]
    for i, v in enumerate(a):
        L.append("a%-3d = %.6g" % (i, v))
    L += ["", "[longitudinal]"]
    for i, v in enumerate(b):
        L.append("b%-3d = %.6g" % (i, v))
    if c is not None:
        L += ["", "# Mz: SAE 870421 shape with peak terms scaled by mu ratio (approximation)",
              "[aligning]"]
        for i, v in enumerate(c):
            L.append("c%-3d = %.6g" % (i, v))
    L += ["", "[limits]"]
    for k, v in limits.items():
        L.append("%-10s = %.6g" % (k, v))
    return "\n".join(L) + "\n"


def main():
    outdir = sys.argv[1] if len(sys.argv) > 1 else '/home/claude/slrr-vm/tyres'
    print("=== redesigned compounds ===\n")
    print("%-16s %-8s %-9s %-7s %-9s %-8s %-9s %s"
          % ("compound", "peak mu", "peak deg", "tail", "N/deg", "falls?",
             "long mu", "long %"))
    mus = []
    for key, label, mu, pdeg, stiff, tail, sens, lmu, lpct in COMPOUNDS:
        a = fit_lateral(mu, Fz_REF, pdeg, stiff, tail, sens)
        # Longitudinal mu is markedly more load-sensitive than lateral. The
        # TTC FSAE slick fit gives -32.9% against -11.7% per +100% load, a
        # factor of 2.8. Applying that ratio rather than reusing the lateral
        # figure, which is what an unsplit model does.
        b = fit_longitudinal(lmu, Fz_REF, lpct, stiff*1.6, tail, sens*2.8)
        m = measure(a, b, Fz_REF)
        mus.append(m['peak_mu'])
        print("%-16s %-8.3f %-9.2f %-7.3f %-9.0f %-8s %-9.3f %.1f"
              % (key, m['peak_mu'], m['peak_deg'], m['tail_frac'], m['stiff'],
                 "yes" if m['falls'] else "NO", m['long_mu'], m['long_pct']))
        limits = dict(maxLoad=8000.0, rollRes=0.012, loadSmooth=2.5, bearing=20.0)
        open("%s/%s.tyre" % (outdir, key), "w").write(
            emit(key, label, a, b, limits, mz_set(mu, a, Fz_REF)))
    print("\nlateral mu spread: %.3f .. %.3f  (%.0f%%)"
          % (min(mus), max(mus), (max(mus)/min(mus)-1)*100))
    print("shipped spread was 0.702 .. 0.885 (26%), and none of them fell.")
    print("\n=== load sensitivity, built in via a1 (no P15/P16 hack) ===")
    a = fit_lateral(1.10, Fz_REF, 7.0, 1250.0, 0.86, 26.0)
    b = fit_longitudinal(1.22, Fz_REF, 10.0, 2000.0, 0.86, 26.0*2.8)
    print("%-10s %-10s %s" % ("Fz (kN)", "peak mu", "peak deg"))
    for fz in (1.0, 2.0, 4.0, 6.0, 8.0):
        m = measure(a, b, fz)
        print("%-10.1f %-10.3f %.2f" % (fz, m['peak_mu'], m['peak_deg']))
    print("\nwrote %d .tyre files to %s" % (len(COMPOUNDS), outdir))


if __name__ == '__main__':
    main()
