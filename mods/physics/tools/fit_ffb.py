#!/usr/bin/env python3
"""
Fit the engine's force-feedback aligning curve (the global 17-float block at
0x60E0B0) to a measured aligning moment.

How the engine turns that block into torque at the rim (claude/force-feedback.md):

    Q(alpha, Fz) = MF(alpha, Fz; block) * P2_wheel          0x43BB30, 0x456463
    strength     = clamp(avg over steered wheels of sign(alpha)*Q, -1, 1)
    spring       : coefficient = strength * FFB_strength*10000,
                   centre at the wheel position where the front slip is zero
    so torque    ~ strength * alpha    (deflection from the centre is
                                        alpha / (steer scale * max steer))

MF here is 0x43BB30 exactly: C = P0, D = (P1*Fz + P2)*Fz,
BCD = (P3*Fz + P4)*exp(-P5*Fz) (no 0.7 in this copy), E = P6*Fz^2+P7*Fz+P8,
x = alpha + P9*Fz + P10 (kept 0, so the curve stays odd), alpha in radians.

Target: the measured Mz of SAE 870421 (the street tyre the mod's street
compound is fitted to), 2..6 kN, 0..15 deg. Real aligning torque peaks early
(~3 deg) and is gone by ~9 deg, while lateral grip peaks later: the steering
goes light as the front tyres reach their limit. The fit has a free overall
gain (the in-game "real FFB strength" slider is that gain), and it is free to
let strength saturate where that matches.

    fit_ffb.py            report
    fit_ffb.py --java     pmApplyFfbCurve() for Tyre.java
"""
import math, sys
import numpy as np
from scipy.optimize import least_squares

ALPHA = np.radians(np.linspace(0.25, 15.0, 60))
FZ = np.array([2000.0, 3000.0, 4000.0, 5000.0, 6000.0])
P2_WHEEL = 1.011        # street compound: friction 1.26375 * 0.8 at a 160 mm patch
# Overall level, applied after the fit by scaling D and BCD together (B and the
# curve's shape stay). 1.0 is the best fit, but its strength reaches 1 (the
# slider's full scale) only at ~5 kN, so a moderately loaded wheel would feel
# ~60 % of stock with no way to turn it up. 1.3 saturates from ~4 kN: torque
# peaks stay at 1.8/2.5/4.2 deg (2/4/6 kN, measured 2.0/3.0/3.7), and the
# error grows from 14 % to 21 % of peak, at high loads where the clamp
# flattens the growth with load.
LEVEL = 1.3

SAE_C = dict(c0=2.40, c1=-2.72, c2=-2.28, c3=-1.86, c4=-2.73, c5=0.110,
             c7=-0.070, c8=0.643, c9=-4.04)
STOCK = [-2.3, 0.0, 1.49, 0.0, 15.2, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0]


def mf(B, C, D, E, x):
    return D * np.sin(C * np.arctan(B * x - E * (B * x - np.arctan(B * x))))


def mz_real(alpha, Fz):
    """SAE 870421 aligning moment, Nm, positive = aligning (restoring)."""
    c = SAE_C
    F = Fz / 1000.0
    C = c['c0']
    D = c['c1'] * F * F + c['c2'] * F
    BCD = (c['c3'] * F * F + c['c4'] * F) * math.exp(-c['c5'] * F)
    B = BCD / (C * D)
    E = c['c7'] * F * F + c['c8'] * F + c['c9']
    return -mf(B, C, D, E, np.degrees(alpha))


def q_engine(P, alpha, Fz):
    C = P[0]
    D = (P[1] * Fz + P[2]) * Fz
    BCD = (P[3] * Fz + P[4]) * math.exp(-P[5] * Fz)
    if C * D == 0:
        return np.zeros_like(alpha)
    B = BCD / (C * D)
    E = P[6] * Fz * Fz + P[7] * Fz + P[8]
    return mf(B, C, D, E, alpha + P[9] * Fz + P[10]) * P2_WHEEL


def torque_model(P, alpha, Fz):
    strength = np.clip(np.sign(alpha) * q_engine(P, alpha, Fz), -1.0, 1.0)
    return strength * alpha


def unpack(v):
    C, P2, P1, P3, P4, P5, P7, P8 = v
    return [C, P1, P2, P3, P4, P5, 0.0, P7, P8, 0.0, 0.0]


def residuals(v, gain_out=None):
    P = unpack(v)
    M = np.concatenate([torque_model(P, ALPHA, F) for F in FZ])
    T = np.concatenate([mz_real(ALPHA, F) for F in FZ])
    g = float(M @ T / (M @ M)) if (M @ M) > 0 else 0.0
    if gain_out is not None:
        gain_out.append(g)
    return (g * M - T) / np.max(np.abs(T))


def fit():
    # Seed: a curve that saturates strength from ~1 deg to past the measured
    # peak and crosses zero at the measured 8.8 deg (4 kN). C = 2.4 (the
    # measured c0); zero where C*atan(B*a) = pi -> B = tan(pi/C)/a0 = 24.3;
    # strength 1 at 3 deg on the falling side -> D(4 kN) ~ 1.2; BCD = B*C*D
    # split between the Fz and constant terms so the zero moves out with load.
    seeds = []
    rng = np.random.default_rng(1)
    for k in range(40):
        D4 = 1.2 * rng.uniform(0.7, 1.6)
        C = 2.4 * rng.uniform(0.9, 1.15)
        B = math.tan(math.pi / C) / math.radians(8.8) * rng.uniform(0.7, 1.3)
        split = rng.uniform(0.0, 1.0)
        BCD = B * C * D4
        seeds.append([C, D4 / 4000.0 / P2_WHEEL, 0.0, BCD * split / 4000.0,
                      BCD * (1 - split), 0.0, 0.0, rng.uniform(-1.0, 0.5)])
    lo = [1.5, 1e-6, -1e-7, 0.0, 0.0, 0.0, -1e-3, -5.0]
    hi = [3.5, 5e-3, 1e-7, 1.0, 500.0, 5e-4, 1e-3, 0.95]
    best = None
    for v0 in seeds:
        v0 = [min(max(x, l + 1e-12), h - 1e-12) for x, l, h in zip(v0, lo, hi)]
        r = least_squares(residuals, v0, bounds=(lo, hi), x_scale='jac', max_nfev=6000)
        if best is None or r.cost < best.cost:
            best = r
    return best


def describe(P, label):
    out = []
    for F in (2000.0, 4000.0, 6000.0):
        t = torque_model(P, ALPHA, F)
        i = int(np.argmax(t))
        z = next((math.degrees(a) for a, v in zip(ALPHA[i:], t[i:]) if v <= 0), None)
        sat = np.mean(np.abs(np.sign(ALPHA) * q_engine(P, ALPHA, F)) >= 1.0) * 100
        out.append('%gkN peak %.1f deg, zero %s, saturated %.0f%% of 0-15 deg' %
                   (F / 1000, math.degrees(ALPHA[i]), ('%.1f deg' % z) if z else '>15 deg', sat))
    print('%-9s %s' % (label, ' | '.join(out)))


def main():
    r = fit()
    P = unpack(r.x)
    for i in (1, 2, 3, 4):
        P[i] *= LEVEL
    r.x = np.array([P[0], P[2], P[1], P[3], P[4], P[5], P[7], P[8]])
    g = []
    residuals(r.x, g)
    err = np.max(np.abs(residuals(r.x)))
    if '--java' in sys.argv:
        print('\t\t// Generated by mods/physics/tools/fit_ffb.py - do not hand-edit.')
        print('\t\t// The force-feedback aligning curve, a global 11-float block at 0x60E0B0')
        print('\t\t// (claude/force-feedback.md). Fitted to the measured aligning moment of')
        print('\t\t// SAE 870421; written whenever a tyre is set up, which is idempotent.')
        print('\t\tpublic void pmApplyFfbCurve()')
        print('\t\t{')
        for i, v in enumerate(P):
            t = ('%.12f' % v).rstrip('0')
            t = t + '0' if t.endswith('.') else t
            print('\t\t\tRawEdit.setF( 0x%X, %s );' % (0x60E0B0 + 4 * i, t))
        print('\t\t}')
        return
    print('fit: worst torque error %.1f%% of peak (2..6 kN, 0..15 deg)' % (err * 100))
    print('block P0..P10:', ' '.join('%.6g' % v for v in P))
    describe(STOCK, 'stock')
    describe(P, 'fitted')
    print('measured  ', end='')
    for F in (2000.0, 4000.0, 6000.0):
        t = mz_real(ALPHA, F)
        i = int(np.argmax(t))
        z = next((math.degrees(a) for a, v in zip(ALPHA[i:], t[i:]) if v <= 0), None)
        print('%gkN peak %.1f deg (%.0f Nm), zero %.1f deg | ' % (F / 1000, math.degrees(ALPHA[i]), t[i], z), end='')
    print()
    print('\nload: torque peak relative to 4 kN')
    for F in (2000.0, 3000.0, 4000.0, 5000.0, 6000.0):
        print('  %4.0f N  stock %.2f  fitted %.2f  measured %.2f' % (
            F, torque_model(STOCK, ALPHA, F).max() / torque_model(STOCK, ALPHA, 4000.0).max(),
            torque_model(P, ALPHA, F).max() / torque_model(P, ALPHA, 4000.0).max(),
            mz_real(ALPHA, F).max() / mz_real(ALPHA, 4000.0).max()))


if __name__ == '__main__':
    main()
