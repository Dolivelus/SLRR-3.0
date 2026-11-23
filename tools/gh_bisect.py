#!/usr/bin/env python3
"""Find a smallest set of decompiled rewrites that makes the check build crash.

usage: gh_bisect.py FRAMES NAME...   (run from the repository root)

Runs build-verify/slrr_vm on the scripted career run with SLRR_VERIFY set
to subsets of the names (rewrites not listed stay translated in that build)
and shrinks the set while it still crashes.
"""
import os, subprocess, sys
frames, names = sys.argv[1], sys.argv[2:]
args = open('tools/city_script.args').read().split()


def crashes(ns):
    env = dict(os.environ, SLRR_VERIFY=','.join(ns))
    try:
        r = subprocess.run(['build-verify/slrr_vm', '/home/claude/slrr-work', '--engine', 'headless', 'nodraw', 'frames', frames] + args,
                           env=env, capture_output=True, text=True, timeout=900)
    except subprocess.TimeoutExpired:
        return False
    return 'CRASH' in r.stderr or 'MessageBox' in r.stderr


if not crashes(names):
    print('no crash'); sys.exit()
n = 2
while len(names) >= 2:
    chunk = max(1, len(names) // n)
    for i in range(0, len(names), chunk):
        rest = names[:i] + names[i + chunk:]
        if rest and crashes(rest):
            names = rest; n = max(n - 1, 2); print('crashes with', len(names), flush=True); break
    else:
        if n >= len(names): break
        n = min(len(names), n * 2)
print('minimal:', ' '.join(names))
