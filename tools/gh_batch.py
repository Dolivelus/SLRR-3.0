#!/usr/bin/env python3
"""Decompiled rewrites in bulk (tools/ghidra2native.py, src/native/gh).

  gh_batch.py stage DECOMP.c PROFILE N   convert the N hottest engine functions
        not rewritten yet, keep those that compile, list them in tools/natives.txt
  gh_batch.py keep VERIFY_LOG...         keep the decompiled rewrites the check
        passed (called, 0 differences); the rest go back to being translated

GH_RETRY_UNCALLED=1 stages again the ones no run had called, GH_RETRY_DIFFER=1
the ones an earlier check found different, GH_RETRY_EFFECTS=1 the ones that draw
or call files (the check cannot see those: tools/gh_detcheck.py can). A rewrite whose only difference is
the dead stack below esp (a compiler temporary its C does not make) is kept
only with GH_DEADSTACK=1, and listed in src/native/gh/deadstack.txt: the end
to end test (screenshots of the scripted runs against the translation's) is
what clears those. GH_EFFECTS=1 likewise keeps ones that draw or call files
(effects.txt), for tools/gh_detcheck.py to clear.

PROFILE is an SLRR_PROFILE sample file (the order: city frame time first,
then the rest by address). Rejected functions are listed in
src/native/gh/rejected.txt with the reason, and not staged again.
"""
import bisect, collections, glob, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GH = os.path.join(ROOT, 'src/native/gh')
STAGE = os.path.join(ROOT, 'src/native/ghtest')
NAT = os.path.join(ROOT, 'tools/natives.txt')
REJ = os.path.join(GH, 'rejected.txt')
UNCALLED = os.path.join(GH, 'uncalled.txt')
DEADSTACK = os.path.join(GH, 'deadstack.txt')   # kept with only dead-stack differences
EFFECTS = os.path.join(GH, 'effects.txt')       # kept although they draw or call files (GH_EFFECTS)   # converted and compiling, but the test run never called them
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import ghidra2native as g2n


def natives():
    out = {}
    for l in open(NAT):
        l = l.strip()
        if l and not l.startswith('#') and '=' in l:
            a, n = l.split('=')
            out[int(a, 16)] = n
    return out


def rejected():
    r = {}
    if os.path.exists(REJ):
        for l in open(REJ):
            p = l.split(' ', 1)
            if p[0].strip(): r[int(p[0], 16)] = p[1].strip() if len(p) > 1 else ''
    return r


def hooks():
    h = set()
    for l in open(os.path.join(ROOT, 'tools/lift_engine.sh')):
        if l.startswith('HOOKS='):
            for kv in l.strip()[6:].split(','):
                if '=' in kv: h.add(int(kv.split('=')[0], 16))
    return h


def order(profile):
    ents = sorted(int(re.match(r'void [ft]_([0-9a-f]+)', l).group(1), 16)
                  for f in glob.glob(os.path.join(ROOT, 'src/gen/engine_[0-9]*.cpp')) for l in open(f)
                  if re.match(r'void [ft]_[0-9a-f]+\(x86::M& m\) \{', l))
    share = collections.Counter()
    for l in open(profile):
        t, pc, n = l.split()
        if t != '0': continue
        i = bisect.bisect_right(ents, int(pc, 16)) - 1
        if i >= 0: share[ents[i]] += int(n)
    return sorted(ents, key=lambda e: (-share[e], e)), share


def check(path):
    r = subprocess.run(['g++', '-std=gnu++17', '-fsyntax-only', '-I' + os.path.join(ROOT, 'src'), path],
                       capture_output=True, text=True)
    first = next((l for l in r.stderr.split('\n') if 'error' in l), '')
    return r.returncode == 0, re.sub(r'^[^ ]* ', '', first)[:150]


def stage(decomp, profile, n):
    funcs = g2n.parse(decomp)
    nat, rej, hk = natives(), rejected(), hooks()
    if os.path.exists(UNCALLED) and not os.environ.get('GH_RETRY_UNCALLED'):   # =1 after the test runs reach more of the game
        rej.update({int(l.split()[0], 16): 'uncalled' for l in open(UNCALLED) if l.strip()})
    if os.environ.get('GH_RETRY_DIFFER'):
        rej = {e: w for e, w in rej.items() if not w.startswith('check:')}
    if os.environ.get('GH_RETRY_CONVERT'):   # the converter or the build refused it: after converter fixes
        rej = {e: w for e, w in rej.items() if not w.startswith(('convert:', 'compile:'))}
    if os.environ.get('GH_RETRY_EFFECTS'):   # draws or file calls: for the whole-state check (gh_detcheck.py)
        rej = {e: w for e, w in rej.items() if not w.startswith(('draws ', 'draws or touches'))}
    only = None
    if os.environ.get('GH_ONLY'):   # =FILE of addresses (a coverage run's [cover] lines): those, whatever they were rejected for before but the whole-state check
        only = {int(l.split()[-1], 16) for l in open(os.environ['GH_ONLY']) if l.strip()}
        rej = {e: w for e, w in rej.items() if w.startswith(('det', 'draws'))}
    os.makedirs(STAGE, exist_ok=True)
    import shutil
    shutil.copy(os.path.join(GH, 'gh.h'), os.path.join(STAGE, 'gh.h'))   # what the staged files include
    for f in glob.glob(os.path.join(STAGE, '*.cpp')): os.remove(f)
    ents, share = order(profile)
    # the engine proper; the script VM and the file/thread layer below and above it
    # depend on registers and uninitialised stack in ways a decompiled C function does not keep
    lo, hi = 0x426000, 0x553000
    if os.environ.get('GH_RANGE'):   # =LO-HI (hex): another part of the engine (the VM, the GI layer, the libraries)
        lo, hi = (int(x, 16) for x in os.environ['GH_RANGE'].split('-'))
    todo = [e for e in ents if lo <= e < hi and e in funcs and e not in nat and e not in rej and e not in hk
            and (only is None or e in only)][:n]
    files, newrej = {}, {}
    for e in todo:
        src, why = g2n.convert(funcs[e], funcs, None)
        if src is None: newrej[e] = 'convert: ' + why; continue
        p = os.path.join(STAGE, '%s.cpp' % why)
        open(p, 'w').write(src)
        files[e] = (p, why)
    with ThreadPoolExecutor(2) as ex:
        res = dict(zip(files, ex.map(lambda e: check(files[e][0]), files)))
    ok = []
    for e, (good, err) in res.items():
        if good:
            os.replace(files[e][0], os.path.join(GH, os.path.basename(files[e][0])))
            ok.append(e)
        else:
            newrej[e] = 'compile: ' + err
            os.remove(files[e][0])
    with open(NAT, 'a') as o:
        for e in sorted(ok): o.write('%x=gh_%x\n' % (e, e))
    with open(REJ, 'a') as o:
        for e, why in sorted(newrej.items()): o.write('%x %s\n' % (e, why))
    print('staged %d: %d compile, %d rejected (%s)' % (len(todo), len(ok), len(newrej),
          ', '.join('%s %d' % kv for kv in collections.Counter(w.split(':')[0] + ':' + w.split(':')[1].split()[0] if ':' in w else w for w in newrej.values()).most_common(6))))


def keep(logs):
    calls, diffs, stack, effn = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
    soft = bool(os.environ.get('GH_DEADSTACK'))
    effok = bool(os.environ.get('GH_EFFECTS'))   # keep ones that draw or call files too (listed in effects.txt)
    effects = set()   # calls that drew or touched files: not checked, so the rewrite is not kept
    for log in logs:   # each run's last report is its total; runs add up
        c, d, st = {}, {}, {}
        tot = False
        for l in open(log, errors='replace'):
            # the totals at exit when the run got there; else the last running report
            m = re.match(r'\[verify-total\] (gh_[0-9a-f]+): (\d+) calls, (\d+) differ, \d+ blocked, (\d+) with effects(?:, (\d+) dead stack only)?', l)
            if m:
                if not tot: c, d, st, tot = {}, {}, {}, True
                c[m.group(1)] = int(m.group(2)); d[m.group(1)] = int(m.group(3)); st[m.group(1)] = int(m.group(5) or 0)
                if int(m.group(4)): effects.add(m.group(1)); effn[m.group(1)] += int(m.group(4))
                continue
            m = re.match(r'\[verify\] (gh_[0-9a-f]+): (\d+) calls, (\d+) differ', l)
            if m and not tot: c[m.group(1)] = int(m.group(2)); d[m.group(1)] = int(m.group(3))
        calls.update(c); diffs.update(d); stack.update(st)
    nat = natives()
    lines = open(NAT).read().split('\n')
    kept, dropped, uncalled = 0, {}, 0
    ds = {int(x, 16) for x in open(DEADSTACK).read().split()} if os.path.exists(DEADSTACK) else set()
    ef = {int(x, 16) for x in open(EFFECTS).read().split()} if os.path.exists(EFFECTS) else set()
    out = []
    for l in lines:
        m = re.match(r'^([0-9a-f]+)=(gh_[0-9a-f]+)$', l.strip())
        if not m: out.append(l); continue
        n = m.group(2)
        committed = subprocess.run(['git', 'cat-file', '-e', 'HEAD:src/native/gh/%s.cpp' % n], cwd=ROOT, capture_output=True).returncode == 0
        if calls.get(n, 0) == 0 and committed and (n not in effects or int(m.group(1), 16) in ef):   # checked in an earlier run, not called in this one: keep
            out.append(l); kept += 1; continue
        e16 = int(m.group(1), 16)
        if (calls.get(n, 0) > 0 or (effok and effn.get(n, 0) > 0)) and diffs.get(n, 0) == 0 and (effok or n not in effects or e16 in ef) \
                and (soft or stack.get(n, 0) == 0 or e16 in ds):
            out.append(l); kept += 1
            if stack.get(n, 0): ds.add(e16)
            if n in effects: ef.add(e16)
        else:
            why = ('check: %d of %d calls differ' % (diffs[n], calls[n]) if diffs.get(n, 0) else   # a difference first: retrying it as an effect is pointless
                   'draws or touches files: the check cannot see it' if n in effects else
                   'not called in the check run' if calls.get(n, 0) == 0 else
                   'check: %d of %d calls differ on the dead stack only' % (stack[n], calls[n]))
            dropped[int(m.group(1), 16)] = why
            if calls.get(n, 0) == 0 and n not in effects: uncalled += 1
            try: os.remove(os.path.join(GH, n + '.cpp'))
            except OSError: pass
    open(NAT, 'w').write('\n'.join(out))
    keptset = set(natives())
    ds &= keptset
    open(DEADSTACK, 'w').write(''.join('%x\n' % e for e in sorted(ds)))
    ef &= keptset
    open(EFFECTS, 'w').write(''.join('%x\n' % e for e in sorted(ef)))
    rl = [l for l in open(REJ) if l.strip() and int(l.split()[0], 16) not in keptset] if os.path.exists(REJ) else []
    open(REJ, 'w').write(''.join(rl))   # a retried one the check now passed is no longer rejected
    with open(REJ, 'a') as o:
        for e, why in sorted(dropped.items()):
            if not why.startswith('not called'): o.write('%x %s\n' % (e, why))
    unc = {int(l.split()[0], 16) for l in open(UNCALLED) if l.strip()} if os.path.exists(UNCALLED) else set()
    unc |= {e for e, why in dropped.items() if why.startswith('not called')}
    unc -= set(natives())   # a retried one the check now passed
    open(UNCALLED, 'w').write(''.join('%x\n' % e for e in sorted(unc)))
    print('kept %d (%d with dead-stack differences only), dropped %d (%d not called, %d differ)' % (kept, len(ds), len(dropped), uncalled, len(dropped) - uncalled))


if __name__ == '__main__':
    if sys.argv[1] == 'stage': stage(sys.argv[2], sys.argv[3], int(sys.argv[4]))
    elif sys.argv[1] == 'keep': keep(sys.argv[2:])
