#!/usr/bin/env python3
"""Check (and optionally repair) saved car files against the part scripts that will load them.

usage: tools/carfile_check.py GAME_ROOT CARFILE... [--fix OUTDIR]

A saved car (a career car, a ROC opponent in cars/racers/ROC_cars) is the tree Part.save wrote:
for each part its resource id, a version, texture, mesh, wear, tear, then (slot, damage, part)
for each attached part up to -1, then what the part's own class adds after super.save. The
loader (Part.load and the classes' load) reads it back in the same order and nothing in the
file says which class wrote a field, so a class that reads more than the one that saved the
file shifts every read after it: a string length of 0x447A0000, a part id from the middle of
a float, createFromFile returns null and Part.load line 149 calls a method on it.

The scripts of SLRR 3.0 give 21 part classes (OilPan, Battery, Bumper, Headlights, Swaybar, ...)
a movable position: their load reads an int and, when it is >= 1, six floats (posX/Y/Z,
rotY/P/R). The ROC opponents' cars were saved before OilPan and Battery had it, so every ROC
race failed loading the first opponent (the original exe the same way). A file is repaired by
writing the int (0: no position) where it is missing.

The class of each part comes from its resource (the "script" line of its .rpk entry), the
class chain from the .class files under GAME_ROOT; what each versioned class reads after
super.load is taken from its load() (tools/tufa_dump.py) as the model below.
"""
import glob, os, re, struct, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rpk  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))


def survey(root):
    """class name -> (super, list of reads in load() after super.load, or None)"""

    out = {}
    for f in glob.glob(os.path.join(root, '**', '*.class'), recursive=True):
        t = subprocess.run([sys.executable, '-P', os.path.join(HERE, 'tufa_dump.py'), f],
                           capture_output=True, text=True).stdout
        m = re.search(r'clss .* name (\S+) super (\S+)', t)
        if not m:
            continue
        reads = None
        mm = re.search(r'method inst flags \d+ load\(Ljava.io.File;\)V tree (\d+)', t)
        if mm:
            n = int(mm.group(1))
            body = re.search(r'^  tree %d .*?(?=^  tree %d |\Z)' % (n, n + 1), t, re.S | re.M).group(0)
            reads = body
        out[m.group(1)] = (m.group(2), reads)
        # an .rpk entry's script line names the class or its file
        out[os.path.relpath(f, root).replace(os.sep, '/').lower()] = m.group(1)
    return out


MOVABLE = ('Bumper ExtraLights Headlights Mirror Quarterpanel RearSeat Sideskirt Splitter SteeringWheel '
           'Taillights TargaTop Window Windshield Wing DecorativeBodyPart AirCooler Battery ExhaustPipe '
           'ExhaustTip OilPan').split()
# what each versioned load() reads after super.load: (version needed, number of 4-byte reads), read
# in order while `v >= needed` (each test in their trees is `v >= N`). From the classes' trees.
STEPS = dict({c: [(1, 6)] for c in MOVABLE}, **{
    'Block': [(1, 1), (2, 1), (3, 4)],             # rpm_idle; RPM_limit; four spark timings
    'Transmission': [(1, 9), (2, 2)],              # eight ratios and the final drive; two more
    'ShockAbsorber': [(1, 2)], 'FuelInjectorSystem': [(1, 2)], 'HeadlightController': [(3, 2)],
    'Canister': [(1, 1)], 'Tyre': [(1, 1)], 'AudioAmplifier': [(1, 1)], 'NOSInjectorSystem': [(1, 1)],
    'TurboCharger': [(1, 1)], 'Camshaft': [(1, 1)], 'MrSir_ShockAbsorber': [(1, 1)],
    'Disc': [(1, 3)], 'MrSir_Spring': [(1, 3)],
    **{'MrSir_%s_%s' % (w, n): [(1, 3)] for w in ('FL_strut', 'FR_strut', 'RL_trailingarm', 'RR_trailingarm') for n in (1, 2)},
})
FIXED = {'Pneumatic_ShockAbsorber': 4}            # float, int, float, float: no version
# Swaybar reads its position like the movable ones and then a float only when its fields say
# it is adjustable: not decidable from the file, so a car with one stops the check there.


def extra(cls):
    return cls.split('.')[-1]


class Car:
    def __init__(self, root, classes, path):
        self.root, self.classes, self.path = root, classes, path
        self.d = open(path, 'rb').read()
        self.end, self.packs = self.table()
        self.cls = {}
        self.inserts = []           # offsets where a missing version int goes
        self.report = []

    def table(self):
        d = self.d
        for st in range(len(d) - 12, 0, -1):
            try:
                n = struct.unpack_from('<I', d, st)[0]
                if not 0 < n < 40:
                    continue
                p, t = st + 4, {}
                for _ in range(n):
                    s, l = struct.unpack_from('<II', d, p); p += 8
                    if not 1 < l < 260 or d[p + l - 1] != 0:
                        raise ValueError
                    t[s] = d[p:p + l - 1].decode('latin1'); p += l
                if len(d) - p in (0, 4):
                    return st, t
            except (ValueError, struct.error):
                pass
        raise SystemExit('%s: no pack table' % self.path)

    def class_of(self, rid):
        slot, entry = rid >> 16, rid & 0xffff
        pack = self.packs.get(slot)
        if pack is None:
            return None, 'pack slot %d not in the file' % slot
        key = pack.replace('\\', '/')
        if key not in self.cls:
            p = os.path.join(self.root, key)
            if not os.path.exists(p):
                self.cls[key] = None
            else:
                data, _, ents, _, _ = rpk.load(p, strict=False)
                m = {}
                for e in ents:
                    txt = data[e.offset:e.offset + e.size]
                    s = re.search(rb'script\s+(\S+)', txt) if e.type == 8 else None
                    m[e.b & 0xffff] = (e.name, s.group(1).decode() if s else None)
                self.cls[key] = m
        m = self.cls[key]
        if m is None:
            return None, 'pack %s missing' % pack
        if entry not in m:
            return None, 'no entry 0x%x in %s' % (entry, pack)
        return m[entry], None

    def chain(self, cls):
        out = []
        cls = self.classes.get(cls.replace('\\', '/').lower(), cls)
        while isinstance(self.classes.get(cls), tuple):
            out.append(cls)
            cls = self.classes[cls][0]
        return list(reversed(out))        # base first: the order the extras are read in

    def u32(self, p):
        return struct.unpack_from('<I', self.d, p)[0]

    def part(self, p, depth):
        rid = self.u32(p)
        info, err = self.class_of(rid)
        name = info[0] if info else '?'
        if err or not info[1]:
            raise ValueError('at %d: part %08x: %s' % (p, rid, err or 'no script'))
        p += 8 + 16                       # id, version; texture, mesh, wear, tear
        while True:
            slot = self.u32(p); p += 4
            if slot == 0xffffffff:
                break
            l = self.u32(p)
            if l > 4096:
                raise ValueError('at %d: slot %d of %s: a string of %d bytes (misaligned)' % (p, slot, name, l))
            p += 4 + l
            pid = self.u32(p); p += 4
            if pid:
                p = self.part(p, depth + 1)
        for c in self.chain(info[1]):
            body = self.classes[c][1]
            if not body or 'java.io.File.read' not in body:
                continue
            k = extra(c)
            if c == 'java.game.parts.Part':
                continue                  # read above
            if k == 'Chassis':
                return None               # the root's own data: every part has been read
            if k in FIXED:
                p += 4 * FIXED[k]; continue
            if k not in STEPS:
                raise ValueError('at %d: %s: %s.load reads data this check does not model' % (p, name, k))
            v = self.u32(p) if p + 4 <= self.end else None
            # a version the class writes, and for a position six
            # ordinary floats: a slot number or a terminator of the parent is not one
            ok = v is not None and v <= (1 if k in MOVABLE else 8)   # a save may write a later version than the load tests
            if ok and k in MOVABLE and v >= 1:
                ok = all(x == 0 or 1e-6 < abs(x) < 1e4 for x in struct.unpack_from('<6f', self.d, p + 4))
            if not ok:
                self.report.append('%s (%s): no version int at %d (the file has %08x there)' % (name, k, p, v or 0))
                self.inserts.append(p)
                continue                  # repaired: version 0, nothing else read
            p += 4 + 4 * sum(n for need, n in STEPS[k] if v >= need)
        return p

    def check(self):
        try:
            self.part(16, 0)              # after the header (SDAT, two version words, a count) the chassis
        except ValueError as e:
            self.report.append('stopped: %s' % e)
        return self.report

    def fixed(self):
        d = self.d
        for p in sorted(self.inserts, reverse=True):
            d = d[:p] + b'\0\0\0\0' + d[p:]
        return d


def main():
    a = sys.argv[1:]
    out = None
    if '--fix' in a:
        i = a.index('--fix'); out = a[i + 1]; del a[i:i + 2]
    root, files = a[0], a[1:]
    classes = survey(root)
    for f in files:
        car = Car(root, classes, f)
        rep = car.check()
        print('%s: %s' % (f, 'ok' if not rep else ''))
        for r in rep:
            print('   ', r)
        if out and car.inserts:
            os.makedirs(out, exist_ok=True)
            open(os.path.join(out, os.path.basename(f)), 'wb').write(car.fixed())


if __name__ == '__main__':
    main()
