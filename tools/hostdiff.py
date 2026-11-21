#!/usr/bin/env python3
"""Compare the x64 host against the real 32-bit engine.

The host was previously validated against a transcription of the published
Tyre sources. That proves the host matches what the .java says; it does not
prove it matches what the ENGINE does. This closes that gap:

  1. Instrument a script method that the game can reach (the handler for
     "DEBUG COMPILE ALL JAVAs" in OptionsDialog is convenient - its button is
     at (150,556) on the options screen at 1024x768).
  2. Have it write results with java.io.File, which produces an 8-byte SDAT
     header followed by, per record, a u32 length INCLUDING the NUL and then
     that many bytes for a string, or 4 raw bytes for a float.
  3. Compile it in-game, restart, press the button again - the first press
     compiles the new handler, the second runs it.
  4. Run the same calls in slrr_vm and diff.

Two traps, both of which produced a confident wrong answer first time:
  - File.open(1) writes an 8-byte SDAT header. Parsing from offset 0 reads
    "SDAT" as a length and finds nothing.
  - "nothing parsed" must be a FAILURE. The first version of this script
    tracked only the worst error, which stayed 0.0 when every value was
    missing, and duly printed PASS.
"""
import struct
import sys


def parse_dump(path):
    """Parse the engine's dump.

    Records are label-then-value. A label beginning "str:" is followed by a
    STRING record, anything else by a float - File.write is overloaded and the
    two encodings differ, so the label has to say which.
    """
    d = open(path, 'rb').read()
    if d[:4] != b'SDAT':
        raise ValueError('not an SDAT file (no header) - %r' % d[:4])
    p = 8                      # magic(4) + version(4)

    SENTINEL = object()          # a null string the engine wrote as len 0

    def read_str(is_label):
        """A length of 0 means a NULL string value - File.write(null) writes a
        zero length and no payload. Treating that as end-of-data truncated the
        dump at the first out-of-range String.token result. Labels are never
        empty, so a zero length where a label is expected really is the end."""
        nonlocal p
        if p + 4 > len(d):
            return None
        ln = struct.unpack_from('<I', d, p)[0]
        p += 4
        if ln == 0:
            return None if is_label else SENTINEL
        if ln > 4096 or p + ln > len(d):
            return None
        v = d[p:p + ln].split(b'\0')[0].decode('latin-1')
        p += ln
        return v

    out = {}
    while p < len(d):
        name = read_str(True)
        if name is None or name == 'END':
            break
        if name.startswith('str:'):
            v = read_str(False)
            if v is None:
                break
            out[name[4:]] = None if v is SENTINEL else v
        elif name.startswith('eng:'):
            # Engine-only observation: a runtime value the host has no
            # equivalent for (cache occupancy, live instance counts). Recorded
            # and printed, never compared - pretending otherwise would either
            # fail forever or require inventing a host value to match.
            if p + 4 > len(d):
                break
            out['~' + name[4:]] = struct.unpack_from('<i', d, p)[0]
            p += 4
        elif name.startswith('int:'):
            # write(int) emits 4 raw bytes; reading them as a float is garbage.
            if p + 4 > len(d):
                break
            out[name[4:]] = struct.unpack_from('<i', d, p)[0]
            p += 4
        else:
            if p + 4 > len(d):
                break
            out[name] = struct.unpack_from('<f', d, p)[0]
            p += 4
    return out


def parse_host(text):
    """Parse `slrr_vm <dir> --hostdiff` output: "name value" lines."""
    out = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 2:
            continue
        if parts[0].startswith('str:'):
            out[parts[0][4:]] = None if parts[1] == '<null>' else parts[1]
            continue
        if parts[0].startswith('int:'):
            out[parts[0][4:]] = float(int(parts[1]))
            continue
        try:
            out[parts[0]] = float(parts[1])
        except ValueError:
            pass
    return out


def main():
    import subprocess
    ap = sys.argv[1:]
    dump = ap[0] if ap else 'hostdiff.bin'
    vm = ap[1] if len(ap) > 1 else '/home/claude/slrr-vm/build/slrr_vm'
    gamedir = ap[2] if len(ap) > 2 else '/home/claude/slrr-work'

    engine = parse_dump(dump)
    r = subprocess.run([vm, gamedir, '--hostdiff'], capture_output=True,
                       text=True)
    host = parse_host(r.stdout)

    # Compare the union, so a value present on only one side is a failure
    # rather than quietly ignored.
    observed = {k[1:]: v for k, v in engine.items() if k.startswith('~')}
    engine = {k: v for k, v in engine.items() if not k.startswith('~')}
    keys = sorted(set(engine) | set(host))
    if not keys:
        print('no records on either side')
        return 1
    print('%-24s %-14s %-14s %s' % ('record', 'ENGINE', 'host', 'rel.err'))
    worst = 0.0
    bad = 0
    for k in keys:
        # Presence must be tested with `in`, not by `.get()` returning None:
        # None is a legitimate VALUE here (a null string), and conflating the
        # two reported a matching pair of nulls as missing.
        have_e, have_h = (k in engine), (k in host)
        ev = engine.get(k)
        hv = host.get(k)
        if not have_e or not have_h:
            bad += 1
            def show(x):
                if x is None:
                    return '-'
                return x if isinstance(x, str) else '%.6f' % x
            print('%-24s %-14s %-14s MISSING on %s'
                  % (k, show(ev) if have_e else '-',
                     show(hv) if have_h else '-',
                     'host' if not have_h else 'engine'))
            continue
        import math
        if isinstance(ev, float) and isinstance(hv, float) \
                and math.isnan(ev) and math.isnan(hv):
            # Both NaN is agreement. `nan != nan`, so the arithmetic path
            # below would score it as a mismatch forever.
            print('%-24s %-14s %-14s %s' % (k, 'nan', 'nan', 'ok (both NaN)'))
            continue
        if ev is None or hv is None or isinstance(ev, str) or isinstance(hv, str):
            # both null, or string-valued
            same = (ev == hv)      # None == None is a match: both null
            if not same:
                bad += 1
            print('%-24s %-14s %-14s %s'
                  % (k, repr(ev), repr(hv), 'ok' if same else 'DIFFER'))
            continue
        # Combined absolute + relative tolerance. Pure relative error is
        # meaningless near zero: the engine returns cos(pi/2) as 4.371e-08
        # where this host returns -0.0, which differ by 4.4e-08 absolutely
        # and by 100% relatively. Both are zero for any purpose.
        adiff = abs(ev - hv)
        err = adiff / max(abs(ev), 1e-9)
        if adiff > 1e-6:
            worst = max(worst, err)
        if adiff > 1e-6 and err >= 1e-6:
            bad += 1
        ok = (adiff <= 1e-6) or (err < 1e-6)
        print('%-24s %-14.6f %-14.6f %.3e  %s'
              % (k, ev, hv, err,
                 'ok' if ok else 'DIFFER'))
    if observed:
        print('')
        print('engine-only observations (not compared):')
        for k in sorted(observed):
            v = observed[k]
            extra = '  = %.1f MiB' % (v / 1048576.0) if abs(v) > 1048576 else ''
            print('  %-24s %12d%s' % (k, v, extra))
    print('')
    print('%d records compared, %d bad, worst relative error %.3e'
          % (len(keys), bad, worst))
    ok = (bad == 0)
    print('PASS - the x64 host matches the real 32-bit engine' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
