#!/usr/bin/env python3
"""Write the extracted Racer Pacejka sets out as .tyre files with provenance."""
import json, os, sys

CATS = {
    'Alfa_Romeo_155':   ('touring',  'Alfa Romeo 155 (DTM-era touring car, slicks)'),
    'Ferrari_333SP':    ('slick',    'Ferrari 333SP (sports prototype slick)'),
    'Ferrari_F189':     ('slick',    'Ferrari F189 (1989 Formula 1 slick)'),
    'Ferrari_F2002':    ('slick',    'Ferrari F2002 (2002 Formula 1 slick)'),
    'Dragster':         ('drag',     'Dragster (gameplay-tuned, see header)'),
    'Fiat_Punto_GT_1998_Dragger': ('drag', 'Fiat Punto GT Dragger'),
}
DRIFT = ('Hiroshi_Fukuda', 'Ken_Maeda', 'Ken_Nomura', 'Nobuteru_Taniguchi',
         'Takahiro_Ueno', 'Toshiki_Yoshioka', 'Youichi_Imamura', 'Yuuki_Izumida')

HEADER = """# {title}
#
# Extracted from a freely distributed Racer (racer.nl) car package by
# tools/racerpac.py. Racer stores Pacejka a/b/c sets directly in car.ini, in
# the published-table convention: Fz in kN, slip angle in degrees, slip ratio
# in percent, camber in degrees. No conversion was applied.
#
# Racer inherits with `pacejka~pacejka`, so this is the base block merged with
# the per-wheel override. Racer also comments inline with ';' after a value
# (e.g. `a3=3200;2800`), which has been stripped.
#
# PROVENANCE: community-authored sim data, not a measured fit. Peak values and
# curve shape are what the car's author tuned for feel. Treat the *relationships*
# between categories as the useful signal, not any single absolute.
#
# MEASURED BEHAVIOUR at Fz = 4 kN, as evaluated by tools/tyrecheck:
#   lateral  peak mu {mu_y:.3f} at {peak_deg:.2f} deg, sliding/peak {slide:.3f},
#            cornering stiffness {stiff:.0f} N/deg
#   longit.  peak mu {mu_x:.3f} at {peak_pct:.1f}% slip
#   aligning peak Mz at {mz_ratio:.2f} of the peak-Fy slip angle
{extra}
[tyre]
name  = {name}
units = pacejka94
"""


def main():
    rows = json.load(open('/tmp/claude-0/-home-claude/1a03f98a-b8fd-5166-98d9-3264198ec008/scratchpad/racer_pacejka.json'))
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    seen = {}
    n = 0
    for r in rows:
        car = r['car']
        base = car.split('/')[0]
        if base in DRIFT:
            cat, title = 'drift', 'D1 Grand Prix drift car (%s)' % car
        elif base in CATS:
            cat, title = CATS[base]
        else:
            cat, title = 'other', car
        key = 'racer_%s_%s' % (cat, car.replace('/', '_').lower())
        if key in seen:
            continue
        seen[key] = True
        m = r['measured']
        extra = '#\n'
        if cat == 'drag' and m['mu_x'] > 2.5:
            extra += ('# WARNING: longitudinal peak mu of %.2f at %.0f%% slip is not\n'
                      '# physical for a tyre. This is a gameplay-tuned set for a\n'
                      '# top-fuel dragster on a prepped surface. b1 is POSITIVE, so\n'
                      '# grip rises with load. Useful as an upper bound, not a tyre.\n'
                      % (m['mu_x'], m['peak_pct']))
        if cat == 'drift':
            extra += ('# Sliding/peak force of %.2f is the defining drift property:\n'
                      '# the tyre keeps most of its grip well past the peak, which is\n'
                      '# what makes a sustained slide controllable. Race sets sit near\n'
                      '# 0.70, so this one number largely decides drivability in a slide.\n'
                      % m['slide'])
        if m['peak_deg'] > 15:
            extra += ('# NOTE: a lateral peak at %.1f deg is far later than a real tyre\n'
                      '# (road 7-10, race 4-8). Authored for feel, not measurement.\n'
                      % m['peak_deg'])
        L = [HEADER.format(title=title, name=title, extra=extra, **m)]
        L.append('')
        L.append('[lateral]')
        L += ['a%-3d = %.6g' % (i, v) for i, v in enumerate(r['a'])]
        L.append('')
        L.append('[longitudinal]')
        L += ['b%-3d = %.6g' % (i, v) for i, v in enumerate(r['b'])]
        L.append('')
        L.append('[aligning]')
        L += ['c%-3d = %.6g' % (i, v) for i, v in enumerate(r['c'])]
        L.append('')
        L.append('[limits]')
        L.append('maxLoad    = 8000')
        L.append('rollRes    = 0.012')
        L.append('loadSmooth = 2.5')
        L.append('bearing    = 20')
        open(os.path.join(outdir, key + '.tyre'), 'w').write('\n'.join(L) + '\n')
        n += 1
    print('wrote %d .tyre files to %s' % (n, outdir))
    for k in sorted(seen):
        print('   %s' % k)


if __name__ == '__main__':
    main()
