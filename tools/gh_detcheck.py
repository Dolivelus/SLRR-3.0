#!/usr/bin/env python3
"""Hold runs with rewrites native against the translation's, all of the engine's state at once.

With SLRR_DETERMINISTIC the threads are scheduled the same way every run, so two runs of a scripted
test that do the same leave the same memory; SLRR_STATE_HASH prints a hash of it every 100 frames.
A run with some rewrites native whose hashes all match the translation's run did nothing the game
can tell apart (at the frames compared): what the side-by-side check cannot see (draws, files, the
dead stack, ecx/edx, flags) included.

    gh_detcheck.py jobs OUTDIR SCRIPT FRAMES N NAME...
        OUTDIR/jobs.txt for tools/run_checks.bat: a run of the translation ("base") and the names
        cut into N groups, each run native alone (det runs); copy OUTDIR to the game as checks\\
        (NAME may be @FILE). SCRIPT: drive_script.args, garage_script.args or a track's .args.
    gh_detcheck.py diff OUTDIR
        per run, the first frame whose hash differs from the base run's (or "same")
"""
import os, re, shutil, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STATE = re.compile(r'\[state\] frame (\d+) ([0-9a-f]{16})')


def names(args):
    out = []
    for a in args:
        if a.startswith('@'): out += [l.strip() for l in open(a[1:]) if l.strip()]
        else: out.append(a)
    return out


def jobs(out, script, frames, n, ns):
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        if f.endswith(('.list', '.log', '.done')) or f == 'jobs.txt': os.remove(os.path.join(out, f))
    n = max(1, min(n, len(ns)))
    groups = [ns[i * len(ns) // n:(i + 1) * len(ns) // n] for i in range(n)]   # contiguous: neighbours together
    lines = ['base %s %d shots 100000 det' % (script, frames)]
    open(os.path.join(out, 'base.list'), 'w').write('none\n')
    for k, g in enumerate(groups):
        open(os.path.join(out, 'g%02d.list' % k), 'w').write('\n'.join(g) + '\n')
        lines.append('g%02d %s %d shots 100000 det' % (k, script, frames))
    open(os.path.join(out, 'jobs.txt'), 'w').write('\r\n'.join(lines) + '\r\n')
    src = os.path.join(ROOT, 'tools', script)
    if not os.path.exists(src): src = os.path.join(ROOT, 'tools', 'tracks', script)
    shutil.copy(src, out)
    shutil.copy(os.path.join(ROOT, 'tools', 'run_checks.bat'), out)
    print('%d names in %d groups, a base run: %d runs' % (len(ns), n, len(lines)))


def hashes(log):
    h = {}
    for l in open(log, errors='replace'):
        for m in STATE.finditer(l): h[int(m.group(1))] = m.group(2)
    return h


def diff(out):
    base = hashes(os.path.join(out, 'base.log'))
    res = {}
    for f in sorted(os.listdir(out)):
        if not f.endswith('.log') or f == 'base.log': continue
        h = hashes(os.path.join(out, f))
        bad = [fr for fr in sorted(base) if fr in h and h[fr] != base[fr]]
        short = max(base) if base else 0
        last = max(h) if h else 0
        res[f[:-4]] = bad[0] if bad else ('same' if last >= short else 'ended at %d' % last)
        print(f[:-4], res[f[:-4]])
    return res


if __name__ == '__main__':
    if len(sys.argv) >= 7 and sys.argv[1] == 'jobs': jobs(sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), names(sys.argv[6:]))
    elif len(sys.argv) == 3 and sys.argv[1] == 'diff': diff(sys.argv[2])
    else: print(__doc__); sys.exit(2)
