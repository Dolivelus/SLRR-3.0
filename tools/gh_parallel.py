#!/usr/bin/env python3
"""Split a batch's check runs across many game windows (a PC with many cores).

    gh_parallel.py jobs OUTDIR N [NAME...]
        writes OUTDIR/jobs.txt and OUTDIR/<job>.list: the staged decompiled
        rewrites (tools/natives.txt, or the names given) cut into N shares,
        each share run on every test script (drive and garage). Copy OUTDIR to
        the game's project folder as checks\\ and start run_checks.bat there.
    gh_parallel.py logs OUTDIR
        the logs a finished round left (for tools/gh_batch.py keep)

Each share's names are checked side by side (SLRR_VERIFY=@list); the rest of
the decompiled rewrites stay translated in that run. GH_NATIVE_GROUPS=FILE adds
runs with those names native and unchecked (SLRR_NATIVE), ten at a time and all
together, on the first 1,200 frames of the drive: what crashes the normal build. A run writes its log to
checks\\<job>.log and its saves to checks\\<job>\\ (SLRR_WRITE_ROOT), started
from checks\\save-template, so the runs do not share a profile.
"""
import os, re, shutil, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPTS = [('drive', 'drive_script.args', 4800), ('garage', 'garage_script.args', 3300)]
# the other tracks (tools/tracks/*.args: the career, then that map from the track selector, then
# the drive): GH_TRACKS=1 runs every share on them too
TPL = os.environ.get('GH_TPL', '')
TRACKS = sorted(f[:-5] for f in os.listdir(os.path.join(ROOT, 'tools', 'tracks')) if f.endswith('.args'))


def staged():
    return [l.split('=')[1].strip() for l in open(os.path.join(ROOT, 'tools/natives.txt')) if re.match(r'^[0-9a-f]+=gh_', l)]


def jobs(out, n, names):
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        if f.endswith(('.list', '.log', '.done')) or f == 'jobs.txt': os.remove(os.path.join(out, f))
    names = names or staged()
    n = max(1, min(n, len(names)))
    shares = [names[i::n] for i in range(n)]   # interleaved: neighbours (often callers and callees) spread out
    lines = []
    scripts = list(SCRIPTS)
    if os.environ.get('GH_TRACKS'):
        scripts += [(t, t + '.args', 4800) for t in TRACKS]
        for t in TRACKS: shutil.copy(os.path.join(ROOT, 'tools', 'tracks', t + '.args'), out)
    for k, share in enumerate(shares):
        for tag, script, frames in scripts:
            job = '%s%02d' % (tag, k)
            open(os.path.join(out, job + '.list'), 'w').write('\n'.join(share) + '\n')
            # GH_TPL=FOLDER: start every run from that template in checks\\ (tpl-harness: the test harness)
            lines.append('%s %s %d' % (job, script, frames) + (' check 0 - %s' % TPL if TPL else ''))
    natv = os.environ.get('GH_NATIVE_GROUPS')   # FILE of names: also run them natively, in groups of 10
    if natv:
        nn = [l.strip() for l in open(natv) if l.strip()]
        for k in range(0, len(nn), 10):
            job = 'native%02d' % (k // 10)
            open(os.path.join(out, job + '.list'), 'w').write('\n'.join(nn[k:k + 10]) + '\n')
            lines.append('%s drive_script.args 1200 native' % job)
        open(os.path.join(out, 'nativeall.list'), 'w').write('\n'.join(nn) + '\n')
        lines.append('nativeall drive_script.args 1200 native')
    open(os.path.join(out, 'jobs.txt'), 'w').write('\n'.join(lines) + '\n')
    for _, script, _ in SCRIPTS: shutil.copy(os.path.join(ROOT, 'tools', script), out)
    tpl = os.path.join(out, 'save-template', 'save')
    if not os.path.exists(tpl):
        src = os.environ.get('SLRR_SAVE_TEMPLATE', '/home/claude/slrr-work/save')
        shutil.copytree(src, tpl)
    print('%d names in %d shares: %d runs' % (len(names), n, len(lines)))


def logs(out):
    return sorted(os.path.join(out, f) for f in os.listdir(out) if f.endswith('.log'))


if __name__ == '__main__':
    if len(sys.argv) >= 4 and sys.argv[1] == 'jobs': jobs(sys.argv[2], int(sys.argv[3]), sys.argv[4:])
    elif len(sys.argv) == 3 and sys.argv[1] == 'logs': print(' '.join(logs(sys.argv[2])))
    else: print(__doc__); sys.exit(2)
