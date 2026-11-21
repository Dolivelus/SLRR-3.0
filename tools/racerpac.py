#!/usr/bin/env python3
"""
Extract Pacejka sets from Racer car.ini files, evaluate them, and identify
which are genuinely distinct rather than copies of a common reference.

Racer stores a0..a10, a111, a112, a12, a13 for the lateral set.

The mapping of those last four onto the '94 Sv terms was WRONG in an earlier
version of this script, which assumed a11=a111, a12=a112, a13=a12, a14=a13 on
the grounds that Racer has exactly four coefficients after a10 and the
18-coefficient '94 Sv needs exactly four. The count matched; the physics did
not. Under that mapping this data gives 283 N/deg of camber thrust at 4 kN,
against a cornering stiffness of 1514 N/deg - roughly ten times what a real
tyre does, where camber stiffness runs a few percent of cornering stiffness.

Racer's a111 is the standard '94 a11, the Fz*gamma coefficient, and its a12
and a13 are the standard a12 and a13:

    Sv = a111*Fz*gamma + a12*Fz + a13

Expressed in the 18-coefficient form pacejka.cpp implements,
Sv = a11*Fz + a12 + (a13*Fz + a14)*gamma*Fz, that is a11 = Racer a12,
a12 = Racer a13, a13 = 0, a14 = Racer a111. Camber thrust then comes out at
33 N/deg at 4 kN, which is physical.

a112 is left UNMAPPED. It has no slot in the '94 form and guessing one is what
caused the error above; it is recorded in each file's header instead.

Racer units follow the published-table convention: Fz in kN, slip angle in
degrees, slip ratio in percent.
"""
import math, os, re, sys, collections, json

D2R = math.pi / 180.0


def magic(B, C, D, E, Sv, x):
    E = min(E, 1.0)
    Bx = B * x
    phi = Bx - E * (Bx - math.atan(Bx))
    return D * math.sin(C * math.atan(phi)) + Sv


def lateral(a, Fz, al, gam=0.0):
    if Fz < 0.05: return 0.0
    D = Fz * (a[1]*Fz + a[2]) * (1 - a[15]*gam*gam)
    if D <= 0: return 0.0
    C = a[0]
    if a[4] == 0: return 0.0
    BCD = a[3]*math.sin(2*math.atan(Fz/a[4]))*(1 - a[5]*abs(gam))
    B = BCD/(C*D + 1e-4)
    Sh = a[8]*Fz + a[9] + a[10]*gam
    Sv = a[11]*Fz + a[12] + (a[13]*Fz + a[14])*gam*Fz
    E = (a[6]*Fz + a[7])*(1 - (a[16]*gam + a[17])*(1 if al+Sh >= 0 else -1))
    return magic(B, C, D, E, Sv, al + Sh)


def longitudinal(b, Fz, k):
    if Fz < 0.05: return 0.0
    D = Fz*(b[1]*Fz + b[2])
    if D <= 0: return 0.0
    C = b[0]
    BCD = (b[3]*Fz*Fz + b[4]*Fz)*math.exp(-b[5]*Fz)
    B = BCD/(C*D + 1e-4)
    Sh = b[9]*Fz + b[10]
    Sv = b[11]*Fz + b[12]
    E = (b[6]*Fz*Fz + b[7]*Fz + b[8])*(1 - b[13]*(1 if k+Sh >= 0 else -1))
    return magic(B, C, D, E, Sv, k + Sh)


def aligning(c, Fz, al, gam=0.0):
    if Fz < 0.05: return 0.0
    D = c[1]*Fz*Fz + c[2]*Fz
    if D == 0: return 0.0
    C = c[0]
    BCD = (c[3]*Fz*Fz + c[4]*Fz)*(1 - c[6]*abs(gam))*math.exp(-c[5]*Fz)
    B = BCD/(C*D + 1e-4)
    Sh = c[11]*gam + c[12]*Fz + c[13]
    Sv = (c[14]*Fz*Fz + c[15]*Fz)*gam + c[16]*Fz + c[17]
    E = (c[7]*Fz*Fz + c[8]*Fz + c[9])*(1 - c[10]*abs(gam))
    return magic(B, C, D, E, Sv, al + Sh)


def blocks(txt):
    """Yield (name, body, depth) for every brace block, tracking nesting so a
    `pacejka~pacejka` inside wheel_rear is distinguishable from the base one."""
    i = 0
    stack = []
    n = len(txt)
    while i < n:
        ch = txt[i]
        if ch == '{':
            # the block name is the last non-empty line before this brace
            head = txt[:i].rstrip()
            nl = head.rfind('\n')
            name = head[nl + 1:].strip()
            stack.append([name, i + 1])
            i += 1
            continue
        if ch == '}':
            if stack:
                name, start = stack.pop()
                yield name, txt[start:i], len(stack)
            i += 1
            continue
        i += 1


def kvs(body):
    """Key/value pairs declared directly in this block, not in nested ones."""
    depth = 0
    out = {}
    for raw in body.split('\n'):
        line = raw
        depth += line.count('{') - line.count('}')
        if depth > 0 or line.count('{'):
            continue
        # Racer comments with ';', and does it INLINE after values:
        #   a3=3200;2800
        # so the comment must be stripped before matching, or the value is lost.
        cut = line.find(';')
        if cut >= 0:
            line = line[:cut]
        m = re.match(r'\s*([A-Za-z_0-9]+)\s*=\s*([-+0-9.eE]+)\s*$', line)
        if m:
            try:
                out[m.group(1)] = float(m.group(2))
            except ValueError:
                pass
    return out


def to_sets(kv):
    a = [0.0] * 18
    for i in range(11):
        a[i] = kv.get('a%d' % i, 0.0)
    # Sv = a111*Fz*gamma + a12*Fz + a13, written in the 18-coefficient form
    # Sv = a11*Fz + a12 + (a13*Fz + a14)*gamma*Fz. See the module docstring:
    # the obvious slot-for-slot mapping is off by ~10x on camber thrust.
    a[11] = kv.get('a12', 0.0)      # Racer a12  -> Fz coefficient
    a[12] = kv.get('a13', 0.0)      # Racer a13  -> constant
    a[13] = 0.0                     # no Fz^2*gamma term in Racer's form
    a[14] = kv.get('a111', 0.0)     # Racer a111 -> Fz*gamma coefficient
    b = [0.0] * 14
    for i in range(13):
        b[i] = kv.get('b%d' % i, 0.0)
    c = [0.0] * 21
    for i in range(18):
        c[i] = kv.get('c%d' % i, 0.0)
    return a, b, c


def parse(path):
    """Racer inherits with `pacejka~pacejka`, so a car's effective set is the
    base block merged with the per-wheel override. Returns a dict of
    axle -> (a, b, c, extras), with 'base' when there is no per-wheel block."""
    txt = open(path, 'r', errors='replace').read()
    base = {}
    overrides = {}
    for name, body, depth in blocks(txt):
        if not name.startswith('pacejka'):
            continue
        kv = kvs(body)
        if not kv:
            continue
        if depth == 0:
            base.update(kv)
        else:
            # find which wheel section encloses it
            idx = txt.find(body)
            head = txt[:idx]
            axle = 'other'
            for tag in ('wheel_front', 'wheel_rear', 'wheel0', 'wheel1',
                        'wheel2', 'wheel3'):
                p = head.rfind(tag)
                if p >= 0:
                    axle = tag if p == max(head.rfind(t) for t in
                        ('wheel_front', 'wheel_rear', 'wheel0', 'wheel1',
                         'wheel2', 'wheel3')) else axle
            overrides.setdefault(axle, {}).update(kv)
    if not base and not overrides:
        return None
    out = {}
    if overrides:
        for axle, ov in overrides.items():
            merged = dict(base)
            merged.update(ov)
            a, b, c = to_sets(merged)
            ex = {k: merged[k] for k in
                  ('optimal_slipratio', 'optimal_slipangle') if k in merged}
            out[axle] = (a, b, c, ex)
    else:
        a, b, c = to_sets(base)
        ex = {k: base[k] for k in
              ('optimal_slipratio', 'optimal_slipangle') if k in base}
        out['base'] = (a, b, c, ex)
    return out


def measure(a, b, c, Fz):
    pk, at = -1e30, 0.0
    s = 0.0
    while s <= 30.0:
        f = lateral(a, Fz, s)
        if f > pk: pk, at = f, s
        s += 0.01
    slide = lateral(a, Fz, 90.0)
    k = (lateral(a, Fz, 0.05) - lateral(a, Fz, -0.05))/0.1
    px, ax = -1e30, 0.0
    s = 0.0
    while s <= 150.0:
        f = longitudinal(b, Fz, s)
        if f > px: px, ax = f, s
        s += 0.05
    mz, mat = 0.0, 0.0
    s = 0.01
    while s <= 30.0:
        v = aligning(c, Fz, s)
        if abs(v) > abs(mz): mz, mat = v, s
        s += 0.01
    return dict(mu_y=pk/(Fz*1000), peak_deg=at, slide=slide/(pk if pk else 1),
                stiff=k, mu_x=px/(Fz*1000), peak_pct=ax,
                mz=mz, mz_deg=mat, mz_ratio=(mat/at if at else 0))


def main():
    roots = sys.argv[1:]
    found = []
    for root in roots:
        for dp, _, names in os.walk(root):
            for nm in names:
                if nm != 'car.ini':
                    continue
                p = os.path.join(dp, nm)
                r = parse(p)
                if not r:
                    continue
                car = os.path.basename(os.path.dirname(p))
                for axle, (a, b, c, ex) in sorted(r.items()):
                    label = car if axle in ('base', 'other') else '%s/%s' % (
                        car, axle.replace('wheel_', ''))
                    found.append((label, p, a, b, c, ex))

    print('found %d car.ini files with a Pacejka block\n' % len(found))

    # cluster by the lateral set, to spot copies of a common reference
    groups = collections.defaultdict(list)
    for label, p, a, b, c, ex in found:
        groups[tuple(round(x, 5) for x in a)].append(label)
    print('=== distinct LATERAL sets: %d ===' % len(groups))
    for key, labels in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        print('  %2d car(s): %s' % (len(labels), ', '.join(sorted(labels)[:6])
                                    + (' ...' if len(labels) > 6 else '')))
        print('       a0=%g a1=%g a2=%g a3=%g a4=%g' % (key[0], key[1], key[2], key[3], key[4]))
    bgroups = collections.defaultdict(list)
    for label, p, a, b, c, ex in found:
        bgroups[tuple(round(x, 5) for x in b)].append(label)
    print('\n=== distinct LONGITUDINAL sets: %d ===' % len(bgroups))
    for key, labels in sorted(bgroups.items(), key=lambda kv: -len(kv[1])):
        print('  %2d car(s): %s' % (len(labels), ', '.join(sorted(labels)[:6])
                                    + (' ...' if len(labels) > 6 else '')))
        print('       b0=%g b1=%g b2=%g b4=%g b5=%g' % (key[0], key[1], key[2], key[4], key[5]))

    print('\n=== evaluated at Fz = 4 kN ===')
    print('%-26s %-7s %-7s %-8s %-7s %-7s %-7s %-7s %s'
          % ('car', 'a0', 'mu_y', 'peak deg', 'slide', 'N/deg', 'mu_x', 'peak %', 'Mz/Fy'))
    seen = set()
    rows = []
    for label, p, a, b, c, ex in sorted(found):
        key = (tuple(round(x, 5) for x in a), tuple(round(x, 5) for x in b))
        if key in seen:
            continue
        seen.add(key)
        m = measure(a, b, c, 4.0)
        rows.append((label, a, b, c, ex, m))
        print('%-26s %-7.3f %-7.3f %-8.2f %-7.3f %-7.0f %-7.3f %-7.1f %.2f'
              % (label[:26], a[0], m['mu_y'], m['peak_deg'], m['slide'],
                 m['stiff'], m['mu_x'], m['peak_pct'], m['mz_ratio']))
    if len(sys.argv) > 1:
        json.dump([dict(car=r[0], a=r[1], b=r[2], c=r[3], extras=r[4],
                        measured={k: v for k, v in r[5].items()})
                   for r in rows],
                  open('/tmp/claude-0/-home-claude/1a03f98a-b8fd-5166-98d9-3264198ec008/scratchpad/racer_pacejka.json', 'w'), indent=1)
        print('\nwrote /tmp/claude-0/-home-claude/1a03f98a-b8fd-5166-98d9-3264198ec008/scratchpad/racer_pacejka.json (%d unique sets)' % len(rows))


if __name__ == '__main__':
    main()
