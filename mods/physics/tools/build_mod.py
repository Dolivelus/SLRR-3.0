#!/usr/bin/env python3
"""
Build the physics mod's release folder and zip.

    build_mod.py <slrr_vm> <game folder> [out dir]

<game folder> needs the scripts (.class/.java) and the .rpk manifests of the
install the mod targets (MethanolFuel / Miran Wichur build 606). Steps:

 1. check pmSetCompound() and pmApplyFfbCurve() in files/.../Tyre.java are
    what fit_compounds.py and fit_ffb.py generate;
 2. check each replaced class's source (shipped, or rebuilt in mrsir/orig)
    compiles to the shipped class byte for byte, so the compiler is right for
    this install and the only difference in ours is the patch;
 3. compile the patched sources in a copy of the scripts: Tyre, ShockAbsorber
    (and MrSir's shock against it), MrSir's eight suspension parts;
 4. run --tyremod on both and check_tyremod.py (mod within 5% of the real
    tyres, FFB curve within 25% of the measured aligning moment);
 5. write manifest.txt (original and new SHA-256 per file) and assemble
    <out>/SLRR3-Physics/ and SLRR3-Physics.zip.
"""
import hashlib, os, shutil, subprocess, sys, tempfile, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
REL_JAVA = 'parts/scripts/rgearpart/reciprocatingrgearpart/src/Tyre.java'
REL_SHOCK = 'parts/scripts/rgearpart/src/ShockAbsorber.java'
REL_SPRING = 'parts/scripts/rgearpart/src/Spring.java'
REL_SWAY = 'parts/scripts/rgearpart/src/Swaybar.java'
SWAYS = 'parts/swaybars/scripts/sways/src'   # SLRRM's bars (each extends Swaybar)
REL_CHASSIS = 'parts/scripts/bodypart/Src/Chassis.java'
MRSIR = 'parts/MrSir_Running_Gear/scripts'


def patched_sources(game=None):
    """(game-relative .java, mod source or None, reference source), in compile order.
    The reference source must reproduce the shipped class before ours is compiled; MrSir's
    suspension classes shipped without source, so the rebuilt originals in mrsir/orig stand
    in. A mod source of None means: recompile the shipped source unchanged (MrSir's shock
    refers to the base class's backup fields by type, which are now float)."""
    out = [(REL_JAVA, os.path.join(MOD, 'files', REL_JAVA), None),
           (REL_SHOCK, os.path.join(MOD, 'files', REL_SHOCK), None),
           (REL_SPRING, os.path.join(MOD, 'files', REL_SPRING), None),
           (REL_CHASSIS, os.path.join(MOD, 'files', REL_CHASSIS), None),
           (MRSIR + '/shocks/src/MrSir_ShockAbsorber.java', None, None)]
    # the anti-roll bar base (every bar tunable, with damping), then every bar recompiled against it
    if game is None or os.path.exists(os.path.join(game, REL_SWAY)):
        out.append((REL_SWAY, os.path.join(MOD, 'files', REL_SWAY), None))
        sways = os.path.join(game, SWAYS) if game else None
        if sways and os.path.isdir(sways):
            for f in sorted(x for x in os.listdir(sways) if x.endswith('.java')):
                out.append((SWAYS + '/' + f, None, None))
    orig = os.path.join(MOD, 'mrsir', 'orig')
    for d in sorted(x for x in os.listdir(orig) if os.path.isdir(os.path.join(orig, x, 'src'))):
        for f in sorted(os.listdir(os.path.join(orig, d, 'src'))):
            out.append(('%s/%s/src/%s' % (MRSIR, d, f), os.path.join(MOD, 'mrsir', 'fixed', d, 'src', f),
                        os.path.join(orig, d, 'src', f)))
    return out


def class_of(rel_java):
    d, f = os.path.split(rel_java)
    return os.path.join(os.path.dirname(d), f[:-5] + '.class').replace(os.sep, '/')


def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit('failed: %s\n%s%s' % (' '.join(cmd), r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    vm, game = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    out = os.path.abspath(sys.argv[3]) if len(sys.argv) > 3 else os.path.join(MOD, 'dist')
    src_java = os.path.join(MOD, 'files', REL_JAVA)

    # 1. generated block is current
    gen = run([sys.executable, os.path.join(HERE, 'fit_compounds.py'), '--java'])
    if gen.strip() not in open(src_java).read():
        sys.exit('files/%s: pmSetCompound() is not what fit_compounds.py --java prints; paste it in.' % REL_JAVA)
    gen = run([sys.executable, os.path.join(HERE, 'fit_ffb.py'), '--java'])
    if gen.strip() not in open(src_java).read():
        sys.exit('files/%s: pmApplyFfbCurve() is not what fit_ffb.py --java prints; paste it in.' % REL_JAVA)

    srcs = patched_sources(game)
    with tempfile.TemporaryDirectory() as tmp:
        work = os.path.join(tmp, 'game')
        shutil.copytree(game, work, ignore=shutil.ignore_patterns('*.dds', '*.scx', '*.ptx', '*.wav', '*.ogg', '*.mp3'))
        files, orig = [], {}
        # 2. the compiler reproduces every shipped class we replace
        for rel, mine, ref in srcs:
            cls = class_of(rel)
            shipped = open(os.path.join(work, cls), 'rb').read()
            if ref:
                os.makedirs(os.path.dirname(os.path.join(work, rel)), exist_ok=True)
                shutil.copy(ref, os.path.join(work, rel))
            run([vm, work, '--compile', os.path.join(work, rel)], cwd=tmp)
            if open(os.path.join(work, cls), 'rb').read() != shipped:
                sys.exit('%s does not compile to the shipped class here; wrong install?' % rel)
            orig[cls] = sha(os.path.join(game, cls))
            g = os.path.join(game, rel)
            orig[rel] = sha(g) if os.path.exists(g) else '-'
            files += [cls, rel]
        stock = run([vm, work, '--tyremod'], cwd=tmp)
        # 3. patched, in order (the shock base before MrSir's shock)
        for rel, mine, ref in srcs:
            if mine:
                shutil.copy(mine, os.path.join(work, rel))
            run([vm, work, '--compile', os.path.join(work, rel)], cwd=tmp)
        mod = run([vm, work, '--tyremod'], cwd=tmp)
        # 4. check
        open(os.path.join(tmp, 'stock.txt'), 'w').write(stock)
        open(os.path.join(tmp, 'mod.txt'), 'w').write(mod)
        r = subprocess.run([sys.executable, os.path.join(HERE, 'check_tyremod.py'),
                            os.path.join(tmp, 'stock.txt'), os.path.join(tmp, 'mod.txt')],
                           capture_output=True, text=True)
        print(r.stdout)
        if r.returncode:
            sys.exit('check_tyremod.py failed')
        # 5. assemble (only what changed: MrSir's shock source is recompiled, not edited)
        files = [f for f in files if orig[f] != sha(os.path.join(work, f))]
        dist = os.path.join(out, 'SLRR3-Physics')
        if os.path.exists(dist):
            shutil.rmtree(dist)
        os.makedirs(dist)
        for f in files:
            d = os.path.join(dist, 'files', f)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy(os.path.join(work, f), d)
        for f in os.listdir(os.path.join(MOD, 'patcher')):
            shutil.copy(os.path.join(MOD, 'patcher', f), dist)
        shutil.copy(os.path.join(MOD, 'README.md'), os.path.join(dist, 'README.md'))
        with open(os.path.join(dist, 'manifest.txt'), 'w', newline='\r\n') as m:
            m.write('# path | SHA-256 of the original it replaces (- = new file) | SHA-256 of the mod file\n')
            for f in files:
                m.write('%s | %s | %s\n' % (f.replace('/', '\\'), orig[f], sha(os.path.join(dist, 'files', f))))
        z = os.path.join(out, 'SLRR3-Physics.zip')
        with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as zf:
            for root, _, names in os.walk(dist):
                for n in names:
                    p = os.path.join(root, n)
                    zf.write(p, os.path.relpath(p, out))
        print('wrote', dist, '(%d files)' % len(files))
        print('wrote', z)


if __name__ == '__main__':
    main()
