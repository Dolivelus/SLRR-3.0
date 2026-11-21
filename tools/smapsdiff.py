#!/usr/bin/env python3
"""Dump a region-level Rss breakdown for a pid, or diff two such dumps.

  smapsdiff.py dump <pid> <out.txt>
  smapsdiff.py diff <a.txt> <b.txt>

Purpose: the engine's own cache counters account for only a fraction of the
process's memory, so this attributes the rest by mapping, which distinguishes
a heap leak from leaked file/device mappings.
"""
import sys


def parse(pid):
    regions = []
    cur = None
    for line in open('/proc/%s/smaps' % pid):
        f = line.split()
        if f and '-' in f[0] and not line.startswith(('Rss', 'Pss', 'Size')):
            try:
                a, b = f[0].split('-')
                a_i, b_i = int(a, 16), int(b, 16)
            except ValueError:
                continue
            path = f[5] if len(f) > 5 else '[anon]'
            cur = {'start': a, 'vsz': b_i - a_i, 'path': path, 'rss': 0}
            regions.append(cur)
        elif line.startswith('Rss:') and cur is not None:
            cur['rss'] = int(f[1])
    return regions


def dump(pid, out):
    regions = parse(pid)
    tot = sum(r['rss'] for r in regions)
    vsz = sum(r['vsz'] for r in regions)
    with open(out, 'w') as fh:
        fh.write('# total_rss_kb %d\n' % tot)
        fh.write('# total_vsz_kb %d\n' % (vsz // 1024))
        fh.write('# nregions %d\n' % len(regions))
        for r in sorted(regions, key=lambda r: -r['rss']):
            fh.write('%s %d %d %s\n' % (r['start'], r['rss'], r['vsz'] // 1024, r['path']))
    print('%s: rss=%d MiB vsz=%d MiB regions=%d'
          % (out, tot // 1024, vsz // 1048576, len(regions)))
    byname = {}
    for r in regions:
        byname[r['path']] = byname.get(r['path'], 0) + r['rss']
    for name, kb in sorted(byname.items(), key=lambda kv: -kv[1])[:8]:
        print('    %-50s %8.1f MiB' % (name[:50], kb / 1024.0))


def load(path):
    hdr, rows = {}, {}
    for line in open(path):
        if line.startswith('#'):
            f = line.split()
            hdr[f[1]] = int(f[2])
            continue
        f = line.split()
        rows[f[0]] = (int(f[1]), int(f[2]), f[3] if len(f) > 3 else '[anon]')
    return hdr, rows


def diff(a, b):
    ha, ra = load(a)
    hb, rb = load(b)
    print('Rss  %d -> %d MiB   (delta %+d MiB)'
          % (ha['total_rss_kb'] // 1024, hb['total_rss_kb'] // 1024,
             (hb['total_rss_kb'] - ha['total_rss_kb']) // 1024))
    print('Vsz  %d -> %d MiB   (delta %+d MiB)'
          % (ha['total_vsz_kb'] // 1024, hb['total_vsz_kb'] // 1024,
             (hb['total_vsz_kb'] - ha['total_vsz_kb']) // 1024))
    print('regions %d -> %d\n' % (ha['nregions'], hb['nregions']))

    grown, added = [], []
    for addr, (rss, vsz, path) in rb.items():
        if addr in ra:
            d = rss - ra[addr][0]
            if d > 2048:
                grown.append((d, addr, path, ra[addr][0], rss))
        elif rss > 2048:
            added.append((rss, addr, path, vsz))
    grown.sort(reverse=True)
    added.sort(reverse=True)

    print('regions that GREW in place (>2 MiB):')
    for d, addr, path, o, n in grown[:12]:
        print('  %s  %+7.1f MiB  (%.1f -> %.1f)  %s'
              % (addr, d / 1024.0, o / 1024.0, n / 1024.0, path))
    print('\nregions that are NEW (>2 MiB Rss):')
    for rss, addr, path, vsz in added[:12]:
        print('  %s  %7.1f MiB rss  %7.1f MiB vsz  %s'
              % (addr, rss / 1024.0, vsz / 1024.0, path))
    print('\nnew-region total: %.1f MiB over %d regions'
          % (sum(r[0] for r in added) / 1024.0, len(added)))
    print('grown-in-place total: %.1f MiB' % (sum(g[0] for g in grown) / 1024.0))


if __name__ == '__main__':
    if sys.argv[1] == 'dump':
        dump(sys.argv[2], sys.argv[3])
    else:
        diff(sys.argv[2], sys.argv[3])
