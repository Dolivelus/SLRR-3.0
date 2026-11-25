#!/usr/bin/env python3
"""Find a smallest set of decompiled rewrites that makes the check build crash.

usage: gh_bisect.py FRAMES NAME...   (run from the repository root)

GH_SCRIPT=FILE another script; GH_NATIVE=1 runs the names natively, unchecked (what the normal build does); GH_TIMEOUT=SECONDS counts a run that long as hung.

Runs build-verify/slrr_vm on the scripted career run with SLRR_VERIFY set
to subsets of the names (rewrites not listed stay translated in that build)
and shrinks the set while it still crashes.
"""
import os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
frames, names = sys.argv[1], sys.argv[2:]
args = open(os.environ.get('GH_SCRIPT', 'tools/city_script.args')).read().split()


def crashes(ns):
    # GH_NATIVE=1: the names run natively, unchecked (SLRR_NATIVE), as in the normal build
    env = (dict(os.environ, SLRR_NATIVE=','.join(ns), SLRR_VERIFY='nothing') if os.environ.get('GH_NATIVE')
           else dict(os.environ, SLRR_VERIFY=','.join(ns)))
    try:
        r = subprocess.run(['build-verify/slrr_vm', '/home/claude/slrr-work', '--engine', 'headless', 'nodraw', 'frames', frames] + args,
                           env=env, capture_output=True, text=True, timeout=int(os.environ.get('GH_TIMEOUT', 900)))
    except subprocess.TimeoutExpired:
        return bool(os.environ.get('GH_TIMEOUT'))   # GH_TIMEOUT=SECONDS: a run that takes longer has hung
    return 'CRASH' in r.stderr or 'MessageBox' in r.stderr


if not crashes(names):
    print('no crash'); sys.exit()
n = 2
while len(names) >= 2:
    chunk = max(1, len(names) // n)
    rests = [names[:i] + names[i + chunk:] for i in range(0, len(names), chunk)]
    rests = [r for r in rests if r]
    found = None
    for j in range(0, len(rests), 2):   # two runs at a time (one per core)
        with ThreadPoolExecutor(2) as ex:
            res = list(ex.map(crashes, rests[j:j + 2]))
        if any(res):
            found = rests[j + res.index(True)]; break
    if found:
        names = found; n = max(n - 1, 2); print('crashes with', len(names), flush=True)
    else:
        if n >= len(names): break
        n = min(len(names), n * 2)
print('minimal:', ' '.join(names))
