#!/usr/bin/env python3
"""
Build the physics mod's release folder and zip.

    build_mod.py <slrr_vm> <game folder> [out dir]

<game folder> needs the scripts (.class/.java) and the .rpk manifests of the
install the mod targets (MethanolFuel / Miran Wichur build 606). Steps:

 1. check pmSetCompound() and pmApplyFfbCurve() in files/.../Tyre.java are
    what fit_compounds.py and fit_ffb.py generate;
 2. check the shipped Tyre.java compiles to the shipped Tyre.class byte for
    byte (so the compiler is right for this install, and the only difference
    in ours is the patch);
 3. compile the patched Tyre.java in a copy of the scripts;
 4. run --tyremod on both and check_tyremod.py (mod within 5% of the real
    tyres, FFB curve within 25% of the measured aligning moment);
 5. write manifest.txt (original and new SHA-256 per file) and assemble
    <out>/SLRR3-Physics/ and SLRR3-Physics.zip.
"""
import hashlib, os, shutil, subprocess, sys, tempfile, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
REL_JAVA = 'parts/scripts/rgearpart/reciprocatingrgearpart/src/Tyre.java'
REL_CLASS = 'parts/scripts/rgearpart/reciprocatingrgearpart/Tyre.class'
FILES = [REL_CLASS, REL_JAVA]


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

    with tempfile.TemporaryDirectory() as tmp:
        work = os.path.join(tmp, 'game')
        shutil.copytree(game, work, ignore=shutil.ignore_patterns('*.dds', '*.scx', '*.ptx', '*.wav', '*.ogg', '*.mp3'))
        # 2. the compiler reproduces the shipped class
        shipped_class = open(os.path.join(work, REL_CLASS), 'rb').read()
        run([vm, work, '--compile', os.path.join(work, REL_JAVA)], cwd=tmp)
        if open(os.path.join(work, REL_CLASS), 'rb').read() != shipped_class:
            sys.exit('the shipped Tyre.java does not compile to the shipped Tyre.class here; wrong install?')
        stock = run([vm, work, '--tyremod'], cwd=tmp)
        orig = {f: sha(os.path.join(game, f)) for f in FILES}
        # 3. patched
        shutil.copy(src_java, os.path.join(work, REL_JAVA))
        run([vm, work, '--compile', os.path.join(work, REL_JAVA)], cwd=tmp)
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
        # 5. assemble
        dist = os.path.join(out, 'SLRR3-Physics')
        if os.path.exists(dist):
            shutil.rmtree(dist)
        os.makedirs(dist)
        for f in FILES:
            d = os.path.join(dist, 'files', f)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy(os.path.join(work, f), d)
        for f in os.listdir(os.path.join(MOD, 'patcher')):
            shutil.copy(os.path.join(MOD, 'patcher', f), dist)
        shutil.copy(os.path.join(MOD, 'README.md'), os.path.join(dist, 'README.md'))
        with open(os.path.join(dist, 'manifest.txt'), 'w', newline='\r\n') as m:
            m.write('# path | SHA-256 of the original it replaces | SHA-256 of the mod file\n')
            for f in FILES:
                m.write('%s | %s | %s\n' % (f.replace('/', '\\'), orig[f], sha(os.path.join(dist, 'files', f))))
        z = os.path.join(out, 'SLRR3-Physics.zip')
        with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as zf:
            for root, _, names in os.walk(dist):
                for n in names:
                    p = os.path.join(root, n)
                    zf.write(p, os.path.relpath(p, out))
        print('wrote', dist)
        print('wrote', z)


if __name__ == '__main__':
    main()
