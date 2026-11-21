#!/usr/bin/env python3
"""Run one script through both the translated code (x86check) and the
original (x86oracle.py) and compare the outputs.
  x86cmp.py SCRIPT [--tol REL]   float-aware comparison of 'r' lines"""
import subprocess, sys, struct, os
HERE = os.path.dirname(os.path.abspath(__file__))
def run(cmd, script):
    p = subprocess.run(cmd, input=script, capture_output=True, text=True)
    if p.returncode: print(p.stderr); 
    return p.stdout.split('\n'), p.stderr
def floats(h):
    b = bytes.fromhex(h)
    return [struct.unpack_from('<f', b, i)[0] for i in range(0, len(b) - 3, 4)]
def compare(script, tol=1e-6, verbose=True, check='/tmp/claude-0/x86check'):
    a, ea = run([check], script)
    b, eb = run([sys.executable, os.path.join(HERE, 'x86oracle.py')], script)
    bad = 0; worst = 0
    for la, lb in zip(a, b):
        if la == lb: continue
        ta, tb = la.split(), lb.split()
        if ta and ta[0] == 'r' and tb and tb[0] == 'r':
            fa, fb = floats(ta[2]), floats(tb[2])
            for k, (x, y) in enumerate(zip(fa, fb)):
                if x == y or (x != x and y != y): continue
                rel = abs(x - y) / max(abs(x), abs(y), 1e-30)
                worst = max(worst, rel)
                if rel > tol:
                    bad += 1
                    if verbose and bad < 20: print('  %s +0x%x: lifted %r original %r' % (ta[1], 4 * k, x, y))
        else:
            bad += 1
            if verbose: print('  lifted  :', la, '\n  original:', lb)
    if len(a) != len(b): bad += 1; print('  line count', len(a), len(b), ea[-500:], eb[-500:])
    return bad, worst
if __name__ == '__main__':
    s = open(sys.argv[1]).read()
    bad, worst = compare(s)
    print('mismatches', bad, 'worst rel', worst)
