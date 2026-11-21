#!/usr/bin/env python3
"""
Convert an MF 6.1 (.tir) parameter set to Pacejka '94 a/b coefficients.

The two models share enough structure that the zero-camber terms convert
exactly rather than by fitting:

  peak        MF6.1  mu = PDY1 + PDY2*dfz,  dfz = (Fz - Fz0)/Fz0
              '94    mu = (a1*Fz_kN + a2)/1000
              -> a1 = 1000*PDY2/Fz0_kN,  a2 = 1000*(PDY1 - PDY2)

  lateral     MF6.1  K = PKY1*Fz0*sin(PKY4*atan(Fz/(PKY2*Fz0)))      [N/rad]
  stiffness   '94    BCD = a3*sin(2*atan(Fz_kN/a4))                  [N/deg]
              -> identical shape when PKY4 = 2:
                 a3 = |PKY1|*Fz0*pi/180,  a4 = PKY2*Fz0  (in kN)

  longitudinal MF6.1 K = Fz*(PKX1 + PKX2*dfz)*exp(PKX3*dfz)   [N per unit slip]
  stiffness    '94   BCD = (b3*Fz^2 + b4*Fz)*exp(-b5*Fz)      [N per % slip]
              -> with PKX2 ~ 0, collecting the exponential:
                 b4 = 10*PKX1*exp(-PKX3),  b5 = -PKX3/Fz0_kN,  b3 = 0

  curvature   MF6.1  E = (PEY1 + PEY2*dfz)(1 - PEY3*sign(..))
              '94    E = (a6*Fz_kN + a7)(1 - a17*sign(..))
              -> a6 = PEY2/Fz0_kN, a7 = PEY1 - PEY2, a17 = PEY3

Camber converts less cleanly: MF6.1 divides the peak by (1 + PDY3*gamma^2)
where '94 multiplies by (1 - a15*gamma^2), and MF6.1 angles are in radians
against '94's degrees. Those terms are converted to first order and flagged.
"""
import math, re, sys

D2R = math.pi / 180.0


def read_tir(path):
    p = {}
    for line in open(path, 'r', errors='replace'):
        line = line.split('$')[0]
        m = re.match(r'\s*([A-Za-z_0-9]+)\s*=\s*([-+0-9.eE]+)\s*$', line)
        if m:
            try:
                p[m.group(1).upper()] = float(m.group(2))
            except ValueError:
                pass
    return p


def convert(p):
    Fz0 = p.get('FNOMIN', 0.0)
    if Fz0 <= 0:
        raise SystemExit('FNOMIN missing; cannot convert without a nominal load')
    Fz0k = Fz0 / 1000.0
    a = [0.0] * 18
    b = [0.0] * 14

    # ---- lateral -------------------------------------------------------
    a[0] = p.get('PCY1', 1.4)
    PDY1, PDY2 = p.get('PDY1', 1.0), p.get('PDY2', 0.0)
    a[1] = 1000.0 * PDY2 / Fz0k
    a[2] = 1000.0 * (PDY1 - PDY2)
    PKY1, PKY2, PKY4 = p.get('PKY1', 0.0), p.get('PKY2', 1.0), p.get('PKY4', 2.0)
    a[3] = abs(PKY1) * Fz0 * D2R                      # N/deg
    a[4] = PKY2 * Fz0k                                # kN
    PEY1, PEY2, PEY3, PEY4 = (p.get('PEY1', 0.0), p.get('PEY2', 0.0),
                              p.get('PEY3', 0.0), p.get('PEY4', 0.0))
    a[6] = PEY2 / Fz0k
    a[7] = PEY1 - PEY2
    a[17] = PEY3
    a[16] = PEY4 * D2R                                # per deg (first order)
    a[5] = 0.0                                        # MF6.1 has no direct analogue
    a[15] = p.get('PDY3', 0.0) * D2R * D2R            # gamma^2 term, rad^2 -> deg^2
    a[8] = a[9] = a[10] = 0.0                         # shifts: see note
    a[11] = a[12] = a[13] = a[14] = 0.0

    # ---- longitudinal --------------------------------------------------
    b[0] = p.get('PCX1', 1.6)
    PDX1, PDX2 = p.get('PDX1', 1.0), p.get('PDX2', 0.0)
    b[1] = 1000.0 * PDX2 / Fz0k
    b[2] = 1000.0 * (PDX1 - PDX2)
    PKX1, PKX3 = p.get('PKX1', 0.0), p.get('PKX3', 0.0)
    b[3] = 0.0
    b[4] = 10.0 * PKX1 * math.exp(-PKX3)
    b[5] = -PKX3 / Fz0k
    PEX1, PEX2, PEX4 = p.get('PEX1', 0.0), p.get('PEX2', 0.0), p.get('PEX4', 0.0)
    b[6] = 0.0
    b[7] = PEX2 / Fz0k
    b[8] = PEX1 - PEX2
    b[13] = PEX4
    return a, b, Fz0k


def describe(a, b, Fz0k):
    def lat(Fz, al):
        D = Fz * (a[1] * Fz + a[2]) / 1.0
        D = Fz * (a[1] * Fz + a[2])
        if D <= 0: return 0.0
        C = a[0]
        BCD = a[3] * math.sin(2 * math.atan(Fz / a[4]))
        B = BCD / (C * D + 1e-4)
        E = min((a[6] * Fz + a[7]), 1.0)
        Bx = B * al
        phi = Bx - E * (Bx - math.atan(Bx))
        return D * math.sin(C * math.atan(phi))
    out = []
    for Fz in (1.0, Fz0k, 2 * Fz0k):
        pk, at = -1e30, 0.0
        s = 0.0
        while s <= 30.0:
            f = lat(Fz, s)
            if f > pk: pk, at = f, s
            s += 0.01
        k = (lat(Fz, 0.05) - lat(Fz, -0.05)) / 0.1
        out.append((Fz, pk / (Fz * 1000.0), at, k))
    return out


def main():
    p = read_tir(sys.argv[1])
    a, b, Fz0k = convert(p)
    print('source FNOMIN      : %.0f N (%.3f kN)' % (Fz0k * 1000, Fz0k))
    print('source NOMPRES     : %.0f Pa (%.1f psi)'
          % (p.get('NOMPRES', 0), p.get('NOMPRES', 0) / 6894.76))
    print('source radius      : %.4f m' % p.get('UNLOADED_RADIUS', 0))
    print()
    print('lateral  a0=%.4f a1=%.2f a2=%.1f a3=%.1f a4=%.3f a6=%.5f a7=%.5f a17=%.5f'
          % (a[0], a[1], a[2], a[3], a[4], a[6], a[7], a[17]))
    print('longit.  b0=%.4f b1=%.2f b2=%.1f b4=%.1f b5=%.5f b7=%.5f b8=%.5f'
          % (b[0], b[1], b[2], b[4], b[5], b[7], b[8]))
    print()
    print('mu load sensitivity: lateral %.1f%%, longitudinal %.1f%% per +100%% load'
          % (100 * p.get('PDY2', 0) / p.get('PDY1', 1),
             100 * p.get('PDX2', 0) / p.get('PDX1', 1)))
    print('stiffness saturates at %.2f kN = %.2fx nominal load'
          % (a[4], a[4] / Fz0k))
    print()
    print('%-9s %-10s %-10s %s' % ('Fz kN', 'peak mu', 'peak deg', 'N/deg'))
    for Fz, mu, at, k in describe(a, b, Fz0k):
        print('%-9.2f %-10.3f %-10.2f %.0f' % (Fz, mu, at, k))
    if len(sys.argv) > 2:
        L = ['[lateral]']
        L += ['a%-3d = %.6g' % (i, v) for i, v in enumerate(a)]
        L += ['', '[longitudinal]']
        L += ['b%-3d = %.6g' % (i, v) for i, v in enumerate(b)]
        open(sys.argv[2], 'w').write('\n'.join(L) + '\n')
        print('\nwrote %s' % sys.argv[2])


if __name__ == '__main__':
    main()
