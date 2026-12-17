#!/usr/bin/env python3
"""
Check the physics mod end to end:

    slrr_vm <stock install>   --tyremod > stock.txt
    slrr_vm <patched install> --tyremod > mod.txt
    check_tyremod.py stock.txt mod.txt

--tyremod runs each install's compiled Tyre.class (SetupTyre then
SetInflation, 205/55 R16 on a 7" rim) through the WheelRef natives and prints
the 17 slots the engine reads, with P2 already scaled by the engine's 0.8.
This script evaluates them with the engine's own formula (0x43BA80 and the
P15/P16 scaling at 0x456313, see fit_compounds.py) on asphalt (surface 1.0)
and compares with the real tyre each compound was fitted to.
"""
import math, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fit_compounds as fc

NAMES = ['street', 'sport', 'supersport', 'drag radial']


def parse(path):
    rows = {}
    for line in open(path):
        t = line.split()
        if len(t) == 19 and t[0].isdigit():
            rows[(int(t[0]), float(t[1]))] = [float(x) for x in t[2:]]
        elif t and t[0] == 'ffb':
            rows['ffb'] = None if '-' in t[1:] else [float(x) for x in t[1:]]
    return rows


def check_ffb(mod):
    """The FFB aligning block the compiled Tyre.class wrote, against SAE 870421."""
    import numpy as np
    import fit_ffb as ff
    P = mod.get('ffb')
    if not P:
        print('\nFFB curve: NOT written by the mod')
        return 1.0
    T = np.concatenate([ff.mz_real(ff.ALPHA, F) for F in ff.FZ])
    M = np.concatenate([ff.torque_model(P, ff.ALPHA, F) for F in ff.FZ])
    g = float(M @ T / (M @ M))
    err = float(np.max(np.abs(g * M - T)) / np.max(np.abs(T)))
    print('\nFFB curve written by the mod: torque within %.1f%% of the measured aligning moment' % (err * 100))
    for F in (2000.0, 4000.0, 6000.0):
        t = ff.torque_model(P, ff.ALPHA, F); m = ff.mz_real(ff.ALPHA, F)
        st = ff.torque_model(ff.STOCK, ff.ALPHA, F)
        print('  %4.0f N  torque peak at %4.1f deg (measured %4.1f, stock %4.1f)' % (
            F, math.degrees(ff.ALPHA[int(np.argmax(t))]), math.degrees(ff.ALPHA[int(np.argmax(m))]),
            math.degrees(ff.ALPHA[int(np.argmax(st))])))
    return err


def engine_force(P, Fz, slip):
    """0x43BA80 with the P15/P16 scaling applied to P4 first (when P16 > 0)."""
    C = P[0] * 1.0
    D0 = P[1] * Fz + P[2]
    if C * D0 * Fz == 0:
        return 0.0
    P4 = P[4] * (P[15] + P[16]) / (Fz + P[16]) if P[16] > 0 else P[4]
    BCD = (P[3] * Fz + P4 * 0.7) * math.exp(-P[5] * Fz)
    B = BCD / (C * D0)
    E = P[6] * Fz * Fz + P[7] * Fz + P[8]
    x = slip + P[9] * Fz + P[10]
    F = D0 * Fz * math.sin(C * math.atan2(B * x - E * (B * x - math.atan(B * x)), 1.0))
    return max(F, 0.0)


def summary(f, Fz):
    angles = [math.radians(d / 10) for d in range(1, 401)]      # 0.1 .. 40 deg
    forces = [f(Fz, a) for a in angles]
    pk = max(forces)
    i = forces.index(pk)
    return pk / Fz, math.degrees(angles[i]), forces[-1] / pk


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    stock, mod = parse(sys.argv[1]), parse(sys.argv[2])
    refs = []
    for name, src, why in fc.COMPOUNDS:
        a = fc.mean_set(src) if isinstance(src, list) else fc.load(os.path.join(fc.TYRES, src))
        refs.append(a)
    print('peak mu / slip angle at peak / force at 40 deg as a fraction of peak, 2.2 bar')
    print('%-12s %-5s  %-22s %-22s %-22s' % ('compound', 'Fz', 'stock', 'SLRR 3.0 mod', 'real tyre'))
    worst = 0.0
    for rt in range(4):
        for Fz in (2000.0, 4000.0, 6000.0):
            s = summary(lambda F, a: engine_force(stock[(rt, 2.2)], F, a), Fz)
            m = summary(lambda F, a: engine_force(mod[(rt, 2.2)], F, a), Fz)
            r = summary(lambda F, a: fc.ref_force(refs[rt], F, a), Fz)
            fmt = lambda t: '%.3f %5.1f deg %.2f' % t
            print('%-12s %-5.0f  %-22s %-22s %-22s' % (NAMES[rt] if Fz == 2000 else '', Fz, fmt(s), fmt(m), fmt(r)))
            # agreement mod vs real up to the real tyre's peak (0..15 deg at most): past it the
            # mod's shape is chosen (fit_compounds.py, C >= 1.6), the source sets do not fall off
            pk = r[0] * Fz
            for d in range(1, int(min(15.0, r[1]) * 10) + 1):
                a = math.radians(d / 10)
                worst = max(worst, abs(engine_force(mod[(rt, 2.2)], Fz, a) - fc.ref_force(refs[rt], Fz, a)) / pk)
    print('\nworst force error, mod vs real tyre, 2/4/6 kN, 0 deg to the real peak: %.1f%% of peak' % (worst * 100))
    print('\npressure (1.8 vs 2.2 bar), cornering stiffness at 4 kN:')
    for rt in range(4):
        k = lambda P: engine_force(P, 4000.0, math.radians(0.2)) / math.radians(0.2)
        print('  %-12s stock %+.1f%%   mod %+.1f%%' % (
            NAMES[rt], (k(stock[(rt, 1.8)]) / k(stock[(rt, 2.2)]) - 1) * 100,
            (k(mod[(rt, 1.8)]) / k(mod[(rt, 2.2)]) - 1) * 100))
    ffb_err = check_ffb(mod)
    # 8%: the street set peaks at 16-20 deg at 6 kN, where C 1.6 bends earlier (5.9% there)
    return 0 if worst < 0.08 and ffb_err < 0.25 else 2


if __name__ == '__main__':
    sys.exit(main())
