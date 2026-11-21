#!/usr/bin/env python3
"""Find features that are implemented in shipped SLRR script but disabled.

UpdateCamber turned up this way: the whole suspension geometry chain is
written, and every call to it is commented out. That is a defect class worth
sweeping for rather than stumbling on.

Reports three things:

  commented calls   a commented-out line that is a method call. Ranked by how
                    many DISTINCT methods a call site disables, because a
                    commented call to a function that is called nowhere else
                    makes that function dead.

  orphan methods    a method defined in a .java file that nothing in the
                    corpus calls, where a COMMENTED call to it does exist.
                    That is the UpdateCamber shape exactly: written, wired,
                    switched off.

  reset loops       assignments of a large sentinel (>= 9999) to something, which
                    is how SLRR disables the instant centres.

  commented decls   a commented-out FIELD DECLARATION or ASSIGNMENT. Calls are
                    not the only thing that gets switched off: the three engine
                    sound slots went out this way -
                        //  int SFX_engine_up = sound:0x00000003r;
                    - and a call-only sweep misses them entirely. Reported when
                    the same identifier is still referenced by live code, which
                    is what makes it a disabled feature rather than a deleted
                    one.

Only .java files are read; the .class files carry no comments.
"""
import os
import re
import sys
import collections

CALL = re.compile(r'\b([A-Za-z_]\w*)\s*\(')
# A commented line: // or inside a /* */ we do not track across lines, so this
# deliberately only catches //, which is what the shipped sources use.
COMMENT = re.compile(r'^\s*//\s*(\S.*)$')
DEFN = re.compile(
    r'^\s*(?:public\s+|private\s+|protected\s+|static\s+|final\s+|native\s+)*'
    r'(?:[A-Za-z_][\w.\[\]]*\s+)([A-Za-z_]\w*)\s*\([^;{]*\)\s*(?:\{|$)')
SENTINEL = re.compile(r'=\s*(\d{4,}(?:\.\d+)?)')

# Words that look like calls but are not.
NOTCALL = {'if', 'while', 'for', 'switch', 'return', 'new', 'catch', 'super',
           'this', 'sizeof', 'print', 'println'}


def main(root):
    live = collections.Counter()      # method name -> live call count
    commented = collections.defaultdict(list)   # name -> [(file,line,text)]
    defined = {}                      # name -> (file, line)
    sentinels = []
    nfiles = 0

    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.java'):
                continue
            path = os.path.join(dirpath, nm)
            try:
                lines = open(path, 'r', errors='replace').read().splitlines()
            except OSError:
                continue
            nfiles += 1
            for i, raw in enumerate(lines, 1):
                m = COMMENT.match(raw)
                if m:
                    body = m.group(1)
                    for c in CALL.findall(body):
                        if c not in NOTCALL:
                            commented[c].append((path, i, body.strip()))
                    continue
                # strip trailing comments before counting live calls
                code = raw.split('//', 1)[0]
                d = DEFN.match(code)
                if d:
                    defined.setdefault(d.group(1), (path, i))
                for c in CALL.findall(code):
                    if c not in NOTCALL:
                        live[c] += 1
                for sv in SENTINEL.findall(code):
                    if float(sv) >= 9999:
                        sentinels.append((path, i, code.strip()))

    print('scanned %d .java files' % nfiles)

    # The UpdateCamber shape: defined, commented calls exist, no live call.
    orphans = []
    for name, sites in commented.items():
        if name not in defined:
            continue
        # A definition line itself matches CALL, so a method with no real
        # callers still shows live >= 1 from its own signature.
        if live.get(name, 0) <= 1:
            orphans.append((len(sites), name, defined[name], sites))
    orphans.sort(reverse=True)

    print('')
    print('=== written, wired, switched off: %d ===' % len(orphans))
    print('(defined in script, every call to it commented out)')
    for n, name, (dfile, dline), sites in orphans:
        print('')
        print('  %s()  defined %s:%d  - %d commented call%s'
              % (name, dfile.replace(root + '/', ''), dline, n,
                 '' if n == 1 else 's'))
        for f, l, t in sites[:4]:
            print('      %s:%d  %s' % (f.replace(root + '/', ''), l, t))


    # --- commented declarations and assignments whose name is still live.
    # A commented CALL is only one way to switch something off. The engine
    # sound slots were disabled as commented field declarations, which a
    # call-only sweep cannot see.
    DECL = re.compile(r'^(?:(?:public|private|protected|static|final)\s+)*'
                      r'(?:int|float|String|boolean|[A-Z]\w*)\s+'
                      r'(\w+)\s*(?:=|;)')
    ASSIGN = re.compile(r'^(\w+(?:\.\w+)*)\s*=[^=]')
    decls = collections.defaultdict(list)
    for name, sites in commented.items():
        pass
    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.java'):
                continue
            path = os.path.join(dirpath, nm)
            try:
                lines = open(path, 'r', errors='replace').read().splitlines()
            except OSError:
                continue
            for i, raw in enumerate(lines, 1):
                m = COMMENT.match(raw)
                if not m:
                    continue
                body = m.group(1).strip()
                d = DECL.match(body) or ASSIGN.match(body)
                if not d:
                    continue
                ident = d.group(1).split('.')[-1]
                if len(ident) < 4:
                    continue
                decls[ident].append((path, i, body))

    # Keep only identifiers that LIVE code still mentions somewhere: a
    # commented declaration nothing refers to is just deleted code.
    liveref = collections.Counter()
    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.java'):
                continue
            try:
                txt = open(os.path.join(dirpath, nm), 'r',
                           errors='replace').read()
            except OSError:
                continue
            for line in txt.splitlines():
                code = line.split('//', 1)[0]
                for w in re.findall(r'\b\w{4,}\b', code):
                    liveref[w] += 1

    kept = [(len(v), k, v) for k, v in decls.items() if liveref.get(k, 0) > 0]
    kept.sort(reverse=True)
    print('')
    print('=== commented-out declarations whose name live code still uses: %d ==='
          % len(kept))
    for n, ident, sites in kept[:25]:
        print('')
        print('  %s  (%d commented site%s, %d live mentions)'
              % (ident, n, '' if n == 1 else 's', liveref[ident]))
        for f, l, t in sites[:3]:
            print('      %s:%d  %s' % (f.replace(root + '/', ''), l, t))

    print('')
    print('=== large sentinel assignments: %d ===' % len(sentinels))
    print('(>= 9999, the idiom SLRR uses to disable the instant centres)')
    seen = set()
    for f, l, t in sentinels:
        key = t
        if key in seen:
            continue
        seen.add(key)
        print('  %s:%d  %s' % (f.replace(root + '/', ''), l, t))


if __name__ == '__main__':
    main(sys.argv[1].rstrip('/'))
