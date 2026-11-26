#!/usr/bin/env python3
"""Hold runs with rewrites native against the translation's, all of the engine's state at once.

With SLRR_DETERMINISTIC the threads are scheduled the same way every run, so two runs of a scripted
test that do the same leave the same memory and draw the same frames; SLRR_STATE_HASH prints a hash
of the memory every 100 frames, and the run saves a screenshot every GH_SHOTS frames (200). A run
with some rewrites native whose hashes and screenshots all match the translation's run did nothing
the game can tell apart at those frames: what the side-by-side check cannot see (draws, files, the
dead stack, ecx/edx, flags) included.

Runs are named RUN_TAG; the translation's run of test TAG is b_TAG.

    gh_detcheck.py pairs OUTDIR LIST TAG...
        per test TAG (drive, garage or a track), the translation's run and one with LIST native
    gh_detcheck.py groups OUTDIR TAG N LIST
        the translation's run of TAG and LIST cut into N groups, each run native alone (to find
        which names make a run differ)
    gh_detcheck.py singles OUTDIR TAG LIST
        the translation's run of TAG and one run per name, native alone: with the PC's runner
        (tools/watch.ps1, a dozen slots, a drive in under a minute) a whole batch in one round
    GH_TPL=FOLDER starts every run from that template in checks\\ (tpl-harness)
    GH_WITH=FILE adds those names to every run but the translation's: a candidate together with
    what is already kept (one that only goes wrong next to other rewrites)
    gh_detcheck.py diff LOGDIR
        per run, the first frame whose hash or screenshot differs from its b_ run (or "same")

LIST is a file of names (or @FILE). Copy OUTDIR to the game as checks\\ and write a new round
name to checks\\go.txt: the runner (run_watch.bat, left open on the PC) runs it and writes
checks\\done.txt; the logs and shots come back from checks\\. (run_checks.bat still works by hand.)
"""
import hashlib, os, re, shutil, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STATE = re.compile(r'\[state\] frame (\d+) ([0-9a-f]{16})(?![0-9a-z])')
SHOT = re.compile(r'\[shot\] frame (\d+) ([0-9a-f]{16})(?![0-9a-z])')   # (not cut off by another line written into it) SLRR_SHOT_HASH: a screenshot as its hash
SHOTS = int(os.environ.get('GH_SHOTS', '200'))
TPL = os.environ.get('GH_TPL', '')   # a run template in checks\\ (tpl-harness: the test harness)


def script(tag):
    if tag == 'drive': return 'drive_script.args', 4800
    if tag == 'garage': return 'garage_script.args', 3300
    return tag + '.args', 4800


def names(path):
    path = path[1:] if path.startswith('@') else path
    return [l.strip() for l in open(path) if l.strip()]


def start(out):
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        p = os.path.join(out, f)
        if os.path.isfile(p): os.remove(p)
    shutil.copy(os.path.join(ROOT, 'tools', 'run_checks.bat'), out)


WITH = []   # GH_WITH=FILE: names native in every run but the translation's (rewrites already kept)


def add(out, lines, run, tag, ns):
    sc, frames = script(tag)
    if ns and WITH: ns = list(ns) + [n for n in WITH if n not in ns]
    open(os.path.join(out, run + '.list'), 'w').write('\n'.join(ns or ['none']) + '\n')
    lines.append('%s %s %d shots %d det' % (run, sc, frames, SHOTS) + (' ' + TPL if TPL else ''))
    src = os.path.join(ROOT, 'tools', sc)
    if not os.path.exists(src): src = os.path.join(ROOT, 'tools', 'tracks', sc)
    shutil.copy(src, out)


def finish(out, lines):
    open(os.path.join(out, 'jobs.txt'), 'w').write('\r\n'.join(lines) + '\r\n')
    print('%d runs' % len(lines))


def pairs(out, lst, tags):
    start(out); lines = []; ns = names(lst)
    for t in tags:
        add(out, lines, 'b_' + t, t, None)
        add(out, lines, 'k_' + t, t, ns)
    finish(out, lines)


def groups(out, tag, n, lst):
    start(out); lines = []; ns = names(lst)
    n = max(1, min(n, len(ns)))
    add(out, lines, 'b_' + tag, tag, None)
    for k in range(n):
        add(out, lines, 'g%02d_%s' % (k, tag), tag, ns[k * len(ns) // n:(k + 1) * len(ns) // n])
    finish(out, lines)


def singles(out, tag, lst):
    start(out); lines = []; ns = names(lst)
    add(out, lines, 'b_' + tag, tag, None)
    for n in ns: add(out, lines, '%s_%s' % (n, tag), tag, [n])
    finish(out, lines)


def state(d, run):
    h = {}
    try:
        for l in open(os.path.join(d, run + '.log'), errors='replace'):
            for m in STATE.finditer(l): h[int(m.group(1))] = m.group(2)
            for m in SHOT.finditer(l): h[('shot', int(m.group(1)))] = m.group(2)
    except OSError: pass
    sd = os.path.join(d, run, 'shots')
    if os.path.isdir(sd):
        for f in os.listdir(sd):
            m = re.match(r'engine(\d+)\.png$', f)
            if m: h[('shot', int(m.group(1)))] = hashlib.md5(open(os.path.join(sd, f), 'rb').read()).hexdigest()
    return h


def diff(d):
    jobs = [l.split()[0] for l in open(os.path.join(d, 'jobs.txt')) if l.strip()]
    res = {}
    for j in jobs:
        if j.startswith('b_'): continue
        tag = j.split('_', 1)[1]
        b, h = state(d, 'b_' + tag), state(d, j)
        bad = sorted([k if isinstance(k, int) else k[1] for k in b if k in h and h[k] != b[k]])
        frames = [k for k in h if isinstance(k, int)]
        crash = 'CRASH' in open(os.path.join(d, j + '.log'), errors='replace').read() if os.path.exists(os.path.join(d, j + '.log')) else False
        res[j] = bad[0] if bad else 'same'
        print('%-16s %-6s to frame %-5s %s' % (j, res[j], max(frames) if frames else 0, 'CRASH' if crash else ''))
    return res


if __name__ == '__main__':
    a = sys.argv
    if os.environ.get('GH_WITH'): WITH = names(os.environ['GH_WITH'])
    if len(a) >= 5 and a[1] == 'pairs': pairs(a[2], a[3], a[4:])
    elif len(a) == 6 and a[1] == 'groups': groups(a[2], a[3], int(a[4]), a[5])
    elif len(a) == 5 and a[1] == 'singles': singles(a[2], a[3], a[4])
    elif len(a) == 3 and a[1] == 'diff': diff(a[2])
    else: print(__doc__); sys.exit(2)
