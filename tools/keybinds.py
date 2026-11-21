#!/usr/bin/env python3
"""Decode SLRR's saved control set into readable key bindings.

  slrr_vm <corpus> --axes > axes.txt
  keybinds.py <game-dir> [control-set-file] [axes-file]

Axis names and values are read from java.io.Input's own static finals in the
corpus, not assumed from declaration order. Key codes are DirectInput
scancodes; the ones named here are the standard DIK_* set, and anything not in
that table is printed as a raw code rather than guessed at.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tufa

# Standard DirectInput scancodes. Only used for display; an unknown code is
# shown raw.
DIK = {
    0x01: 'ESCAPE', 0x02: '1', 0x03: '2', 0x04: '3', 0x05: '4', 0x06: '5',
    0x07: '6', 0x08: '7', 0x09: '8', 0x0A: '9', 0x0B: '0', 0x0C: 'MINUS',
    0x0D: 'EQUALS', 0x0E: 'BACK', 0x0F: 'TAB', 0x10: 'Q', 0x11: 'W',
    0x12: 'E', 0x13: 'R', 0x14: 'T', 0x15: 'Y', 0x16: 'U', 0x17: 'I',
    0x18: 'O', 0x19: 'P', 0x1A: 'LBRACKET', 0x1B: 'RBRACKET', 0x1C: 'RETURN',
    0x1D: 'LCONTROL', 0x1E: 'A', 0x1F: 'S', 0x20: 'D', 0x21: 'F', 0x22: 'G',
    0x23: 'H', 0x24: 'J', 0x25: 'K', 0x26: 'L', 0x27: 'SEMICOLON',
    0x28: 'APOSTROPHE', 0x29: 'GRAVE', 0x2A: 'LSHIFT', 0x2B: 'BACKSLASH',
    0x2C: 'Z', 0x2D: 'X', 0x2E: 'C', 0x2F: 'V', 0x30: 'B', 0x31: 'N',
    0x32: 'M', 0x33: 'COMMA', 0x34: 'PERIOD', 0x35: 'SLASH', 0x36: 'RSHIFT',
    0x37: 'MULTIPLY', 0x38: 'LMENU', 0x39: 'SPACE', 0x3A: 'CAPITAL',
    0x3B: 'F1', 0x3C: 'F2', 0x3D: 'F3', 0x3E: 'F4', 0x3F: 'F5', 0x40: 'F6',
    0x41: 'F7', 0x42: 'F8', 0x43: 'F9', 0x44: 'F10', 0x45: 'NUMLOCK',
    0x46: 'SCROLL', 0x47: 'NUMPAD7', 0x48: 'NUMPAD8', 0x49: 'NUMPAD9',
    0x4A: 'SUBTRACT', 0x4B: 'NUMPAD4', 0x4C: 'NUMPAD5', 0x4D: 'NUMPAD6',
    0x4E: 'ADD', 0x4F: 'NUMPAD1', 0x50: 'NUMPAD2', 0x51: 'NUMPAD3',
    0x52: 'NUMPAD0', 0x53: 'DECIMAL', 0x57: 'F11', 0x58: 'F12',
    0x9C: 'NUMPADENTER', 0x9D: 'RCONTROL', 0xB5: 'DIVIDE', 0xB8: 'RMENU',
    0xC7: 'HOME', 0xC8: 'UP', 0xC9: 'PRIOR', 0xCB: 'LEFT', 0xCD: 'RIGHT',
    0xCF: 'END', 0xD0: 'DOWN', 0xD1: 'NEXT', 0xD2: 'INSERT', 0xD3: 'DELETE',
}


def axis_names(axes_file):
    """AXIS_* name -> value.

    Produced by `slrr_vm <corpus> --axes`, which runs java.io.Input's static
    initialisers in the validated interpreter. Reading them from the corpus
    matters: the declaration order looks sequential, but assuming that is
    exactly the kind of guess this project keeps getting burned by.
    """
    out = {}
    if not axes_file or not os.path.isfile(axes_file):
        return out, 'no axes file (run: slrr_vm <corpus> --axes > axes.txt)'
    for line in open(axes_file):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split()
        if len(parts) != 2:
            continue
        try:
            out[parts[0]] = int(parts[1])
        except ValueError:
            pass
    return out, None


def parse_controls(path):
    d = open(path, 'rb').read()
    if d[:4] != b'SDAT':
        return None, 'not an SDAT file'
    p = 8
    if d[p:p+4] != b'CTRL':
        return None, 'no CTRL chunk at %d' % p
    p += 4
    _chunksz = tufa.u32(d, p); p += 4
    ndev = tufa.u32(d, p); p += 4
    devices = []
    for _ in range(ndev):
        ln = tufa.u32(d, p); p += 4
        devices.append(d[p:p+ln-1].decode('latin-1')); p += ln
    nrec = tufa.u32(d, p); p += 4
    recs = []
    REC = 36
    for _ in range(nrec):
        if p + REC > len(d):
            break
        f = struct.unpack_from('<5I4f', d, p)
        recs.append(f)
        p += REC
    # After the bindings comes a second block: a count, then one entry per
    # axis of (axis id + 5 floats). Only the four axes a keyboard has to fake
    # an analog input for appear here, which is what identifies it - a digital
    # key has to be ramped into an analog axis, and these are the rates.
    ramps = []
    trailer = b''
    if p + 4 <= len(d):
        nramp = tufa.u32(d, p); p += 4
        if 0 < nramp <= 64:
            for _ in range(nramp):
                if p + 24 > len(d):
                    break
                ax = tufa.u32(d, p)
                fs = struct.unpack_from('<5f', d, p + 4)
                ramps.append((ax, fs))
                p += 24
        else:
            p -= 4
        trailer = d[p:]
    return {'devices': devices, 'records': recs, 'ramps': ramps,
            'trailer': trailer, 'consumed': p, 'size': len(d)}, None


def main():
    game = sys.argv[1] if len(sys.argv) > 1 else '.'
    cs = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        game, 'save', 'controls', 'active_control_set')
    axes_file = os.environ.get('SLRR_AXES', os.path.join(game, 'axes.txt'))
    if len(sys.argv) > 3:
        axes_file = sys.argv[3]
    axes, err = axis_names(axes_file)
    if err:
        print('axis names: %s' % err)
    byval = {}
    for k, v in axes.items():
        if k.startswith('AXIS_'):
            byval.setdefault(v, k)
    print('axis constants read from java.io.Input: %d' % len(byval))

    cfg, err = parse_controls(cs)
    if err:
        print('control set: %s' % err)
        return 1
    print('devices (%d):' % len(cfg['devices']))
    for i, dv in enumerate(cfg['devices']):
        print('  [%d] %s' % (i, dv))
    print('bindings: %d   (parsed %d of %d bytes)'
          % (len(cfg['records']), cfg['consumed'], cfg['size']))
    print()
    # DIK names apply to a KEYBOARD only. For a pad or wheel the same field is
    # an axis/button index, so naming it after a scancode would be fiction -
    # the first version of this script printed "ESCAPE" for a gamepad axis.
    kbd = set(i for i, d in enumerate(cfg['devices'])
              if 'keyboard' in d.lower())

    print('%-28s %-24s %-14s %s' % ('axis', 'device', 'input', 'scales'))
    cur = None
    for r in cfg['records']:
        n0, axis, dev, key, n4, a, b, c, e = r
        if dev != cur:
            print('  --')
            cur = dev
        aname = byval.get(axis, 'axis#%d' % axis)
        dname = cfg['devices'][dev] if dev < len(cfg['devices']) else '?%d' % dev
        if dev in kbd:
            iname = DIK.get(key, 'key 0x%02X' % key)
        else:
            iname = 'input %d' % key
        print('%-28s %-24s %-14s %g %g %g %g%s'
              % (aname, dname[:24], iname, a, b, c, e,
                 '' if n0 == 1 and n4 == 0 else '  [f0=%d f4=%d]' % (n0, n4)))

    if cfg['ramps']:
        print()
        print('analog ramp parameters (%d axes) - how a digital key is turned'
              % len(cfg['ramps']))
        print('into an analog value; only the axes a keyboard must fake appear:')
        print('  %-24s %8s %8s %8s %8s %8s'
              % ('axis', 'f0', 'f1', 'f2', 'f3', 'f4'))
        for ax, fs in cfg['ramps']:
            print('  %-24s %8g %8g %8g %8g %8g'
                  % (byval.get(ax, 'axis#%d' % ax), fs[0], fs[1], fs[2],
                     fs[3], fs[4]))
    if cfg['trailer']:
        print()
        print('unparsed trailer: %d bytes  %s'
              % (len(cfg['trailer']), cfg['trailer'].hex()))
    return 0


if __name__ == '__main__':
    sys.exit(main())
