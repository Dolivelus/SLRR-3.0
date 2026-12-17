#!/usr/bin/env python3
"""
Fit the engine's own tyre slots to real tyre data, one set per compound.

The engine (Slrr_GI.exe 0x43BA80, read with sym87.py, and the call site at
0x456357) evaluates, per wheel and step:

    C   = P0 * 1.0                       (WheelSilictionMult, 0x617FC8 = 1.0)
    D0  = P1*Fz + P2                     P2 is rebuilt each step as
                                         friction * surface * 0.8 (0x618710)
    K   = Fz * (P3*Fz + 0.7*P4) * exp(-P5*Fz)      cornering stiffness (B*C*D)
          with P4 first scaled in place by (P15+P16)/(Fz+P16) when P16 > 0
    E   = P6*Fz^2 + P7*Fz + P8
    F   = D0*Fz * sin(C*atan(Bx - E*(Bx - atan Bx))),  B = K/(C*D0*Fz), >= 0

Fz in N, slip in engine units (radians for the lateral case). One block serves
both axes, so the fit is made to the LATERAL data - that is where handling
lives. The longitudinal stiffness then comes out softer than real tyres' (the
peak slip ratio moves out); see README.

Published '94 a-sets use Fz in kN and slip angle in degrees:
    mu(Fz)  = (a1*Fz + a2) / 1000
    K(Fz)   = a3 * sin(2*atan(Fz/a4))          N/deg
    E(Fz)   = a6*Fz + a7

Output: per compound C, P1, friction (the value for setFriction, i.e. P2 before
surface and the 0.8), stiffness (setStiffness, before the 0.7), P15, P16,
P7, P8, and the fit error. --java prints the constants block for Tyre.java.
"""
import math, sys, os

HERE = os.path.dirname(os.path.abspath(__file__))
TYRES = os.path.normpath(os.path.join(HERE, '..', '..', '..', 'tyres'))

FRICTION_MULT = 0.8      # 0x618710, applied to P2 every step
STIFF_MULT = 0.7         # literal 0.699999988 inside 0x43BA80
FZ = [1000.0 + 250.0 * i for i in range(25)]      # 1..7 kN

# compound index (Tyre.tcSTREET..tcDRAGRADIAL) -> source set, why
COMPOUNDS = [
    ("street (hard)",     "sae870421_street.tyre",
     "measured passenger radial, SAE 870421"),
    ("sport (medium)",    ["racer/racer_drift_hiroshi_fukuda_front.tyre",
                           "racer/racer_drift_ken_maeda_front.tyre",
                           "racer/racer_drift_takahiro_ueno_front.tyre",
                           "racer/racer_drift_toshiki_yoshioka_front.tyre"],
     "D1GP drift cars: road-legal performance tyres (mean of four)"),
    ("supersport (soft)", "racer/racer_touring_alfa_romeo_155.tyre",
     "touring-car tyre, Alfa Romeo 155"),
    ("drag radial",       "racer/racer_drag_fiat_punto_gt_1998_dragger_rear.tyre",
     "drag radial, Fiat Punto GT dragster rear"),
]


def load(path):
    s, sec = {}, None
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.split('#')[0].split(';')[0].strip()
        if not line:
            continue
        if line.startswith('['):
            sec = line.strip('[]').strip()
            continue
        if '=' in line:
            k, v = [x.strip() for x in line.split('=', 1)]
            try:
                s[(sec, k)] = float(v)
            except ValueError:
                pass
    return {k: s.get(('lateral', k), 0.0) for k in
            ('a0', 'a1', 'a2', 'a3', 'a4', 'a6', 'a7')}


def mean_set(paths):
    sets = [load(os.path.join(TYRES, p)) for p in paths]
    return {k: sum(x[k] for x in sets) / len(sets) for k in sets[0]}


def target(a):
    mu = lambda F: (a['a1'] * F / 1000 + a['a2']) / 1000
    K = lambda F: a['a3'] * math.sin(2 * math.atan((F / 1000) / a['a4'])) * 180 / math.pi
    return mu, K


def fit(a):
    mu, Kt = target(a)
    C = a['a0']
    # peak: D0 = P1*Fz + P2*0.8 (surface 1.0). The a-set is linear in Fz: exact.
    P1 = a['a1'] / 1e6
    friction = (a['a2'] / 1000) / FRICTION_MULT
    # stiffness: K = 0.7 * S * (P15+P16) * Fz/(Fz+P16). P15 = 0, so
    # K = 0.7 * S * P16 * Fz/(Fz+P16) - one shape parameter (P16) and one scale.
    # P5 adds exp(-P5*Fz), which lets stiffness peak and fall as measured
    # tyres' does (a4 is that peak load).
    best = None
    t = [Kt(F) for F in FZ]
    for P5 in [0.0] + [1e-6 * 1.08 ** i for i in range(110)]:
        # P16 = 0 switches the engine's (P15+P16)/(Fz+P16) scaling off (it
        # runs only when P16 > 0), so stiffness is then 0.7*S*Fz*exp(-P5*Fz).
        for P16 in [0.0] + [200.0 * 1.06 ** i for i in range(110)]:
            g = [(F / (F + P16) if P16 > 0 else 1.0) * math.exp(-P5 * F) for F in FZ]
            # least squares on relative error: minimise sum((A*g/t - 1)^2)
            num = sum(gi / ti for gi, ti in zip(g, t))
            den = sum((gi / ti) ** 2 for gi, ti in zip(g, t))
            A = num / den
            err = math.sqrt(sum((A * gi / ti - 1) ** 2 for gi, ti in zip(g, t)) / len(FZ))
            if best is None or err < best[0]:
                best = (err, P16, A, P5)
    err, P16, A, P5 = best
    S = A / (STIFF_MULT * P16) if P16 > 0 else A / STIFF_MULT
    P7 = a['a6'] / 1000.0
    P8 = a['a7']
    return dict(C=C, P1=P1, friction=friction, stiffness=S, P15=0.0, P16=P16, P5=P5,
                P7=P7, P8=P8, kerr=err, mu=mu, Kt=Kt)


def legacy_force(p, Fz, slip, surface=1.0):
    C = p['C']
    D0 = p['P1'] * Fz + p['friction'] * surface * FRICTION_MULT
    if C * D0 == 0:
        return 0.0
    P4 = p['stiffness'] * (p['P15'] + p['P16']) / (Fz + p['P16']) if p['P16'] > 0 else p['stiffness']
    K = Fz * (STIFF_MULT * P4) * math.exp(-p['P5'] * Fz)
    B = K / (C * D0 * Fz)
    E = p['P7'] * Fz + p['P8']
    x = slip
    F = D0 * Fz * math.sin(C * math.atan(B * x - E * (B * x - math.atan(B * x))))
    return max(F, 0.0)


def ref_force(a, Fz, alpha_rad):
    """The '94 lateral pure-slip curve, shifts zero, camber zero."""
    Fk = Fz / 1000
    C = a['a0']
    D = (a['a1'] * Fk + a['a2']) * Fk
    BCD = a['a3'] * math.sin(2 * math.atan(Fk / a['a4']))
    B = BCD / (C * D)
    E = a['a6'] * Fk + a['a7']
    x = math.degrees(alpha_rad)
    return D * math.sin(C * math.atan(B * x - E * (B * x - math.atan(B * x))))


def main():
    rows = []
    for idx, (name, src, why) in enumerate(COMPOUNDS):
        a = mean_set(src) if isinstance(src, list) else load(os.path.join(TYRES, src))
        p = fit(a)
        # Shape past the peak. The source sets are fitted (and checked below) over 0..15 deg,
        # where their low C (1.2-1.3: street, sport, drag) is right, but past it they hold
        # their peak out to 25-35 deg: a front sliding at full lock still turned the car
        # (Delo, 2026-12-17). C = 1.6 keeps the peak mu and the cornering stiffness and puts
        # the peak at about 5-9 deg with 75-90 % left at 25 deg (street at 7 kN still peaks
        # late: its stiffness falls with load in the data).
        p['C_fit'] = p['C']
        p['C'] = max(p['C'], 1.6)
        # whole-curve check: 1..7 kN, 0..15 deg
        worst = 0.0
        for Fz in FZ:
            peak = max(ref_force(a, Fz, math.radians(d / 4)) for d in range(61))
            for d in range(1, 61):
                al = math.radians(d / 4)
                worst = max(worst, abs(legacy_force(p, Fz, al) - ref_force(a, Fz, al)) / peak)
        p['curve_err'] = worst
        tail = math.sin(p['C'] * math.pi / 2)
        rows.append((idx, name, why, p, tail))

    if '--java' in sys.argv:
        # Plain decimals only and an if-chain: the engine's compiler dialect
        # is not assumed to take exponent literals or array initialisers.
        def dec(v):
            t = ('%.10f' % v).rstrip('0')
            return t + '0' if t.endswith('.') else t
        names = ['tcSTREET', 'tcSPORT', 'tcSUPERSPORT', 'tcDRAGRADIAL']
        out = ['\t\t// Generated by mods/physics/tools/fit_compounds.py - do not hand-edit.',
               '\t\tpublic void pmSetCompound( int RT )',
               '\t\t{']
        for i, (idx, name, why, p, tail) in enumerate(rows):
            kw = 'if' if i == 0 else 'else if'
            out.append('\t\t\t%s (RT == %s) // %s: %s' % (kw, names[idx], name, why))
            out.append('\t\t\t{')
            for f, k in (('pm_C', 'C'), ('pm_P1', 'P1'), ('pm_fric', 'friction'),
                         ('pm_stiff', 'stiffness'), ('pm_P5', 'P5'), ('pm_P16', 'P16'),
                         ('pm_P7', 'P7'), ('pm_P8', 'P8')):
                out.append('\t\t\t\t%s = %s;' % (f, dec(p[k])))
            out.append('\t\t\t}')
        out.append('\t\t}')
        print('\n'.join(out))
        return

    print('%-19s %-6s %-7s %-7s %-7s %-6s %-7s %-7s %-7s' %
          ('compound', 'C', 'mu@2kN', 'mu@4kN', 'mu@6kN', 'slide', 'K@4kN', 'K fit', 'curve'))
    for idx, name, why, p, tail in rows:
        print('%-19s %-6.3f %-7.3f %-7.3f %-7.3f %-6.3f %-7.0f %-7.3f %-7.3f' %
              (name, p['C'], p['mu'](2000), p['mu'](4000), p['mu'](6000), tail,
               p['Kt'](4000) / 57.2958, p['kerr'], p['curve_err']))
    print('\nslide = asymptotic force / peak (1.000 means no breakaway).')
    print('K fit = rms relative error of cornering stiffness over 1..7 kN.')
    print('curve = worst force error over 1..7 kN x 0..15 deg, as a fraction of peak.')
    print()
    for idx, name, why, p, tail in rows:
        print('%-19s %s' % (name, why))
        print('    setSliction %.4f  P1 %.4e  setFriction %.4f  setStiffness %.4f  P15 0  P16 %.1f  P5 %.3e  P7 %.4e  P8 %.4f'
              % (p['C'], p['P1'], p['friction'], p['stiffness'], p['P16'], p['P5'], p['P7'], p['P8']))


if __name__ == '__main__':
    main()
