#!/usr/bin/env python3
"""The physics mod's versions of MrSir's eight suspension parts: the rebuilt originals
(orig/, byte-identical to the shipped classes) with these fixes.

1. old_camber, old_toe, old_spacer were declared int while camber, toe and spacer are float:
   cancelling a tuning session restored camber cut to whole degrees, and a fractional camber
   always counted as changed (time spent). Now float.
2. Front struts: a tunable caster (default 5 deg, 0..10 in 0.5 steps), saved as save version 3
   (older saves load as before and get the default). It is kept in its own field,
   caster_angle, and NOT sent through setSuspensionGeometry's pitch (the inherited `caster`
   stays 0): the engine uses the wheel's rotation in ways not yet mapped, and caster's real
   effects (mechanical trail, camber gain with steering) come from the engine tyre work, which
   reads caster_angle. getCasterDeg() returns it.

Writes fixed/<dir>/src/<class>.java.
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ORIG = os.path.join(HERE, '..', 'orig')
FIXED = os.path.join(HERE, '..', 'fixed')


def squeeze(src):
    """The originals keep the author's line numbers (blank runs); the fixed ones need not."""
    return re.sub(r'(\r?\n){3,}', '\r\n\r\n', src)


def rep(s, old, new, count=1):
    if s.count(old) != count:
        sys.exit('expected %d x %r, found %d' % (count, old, s.count(old)))
    return s.replace(old, new)


def fix(src, front):
    s = squeeze(src)
    for f in ('camber', 'toe', 'spacer'):
        s = rep(s, 'int old_%s = 0;' % f, 'float old_%s = 0.0;' % f)
    s = rep(s, 'float min_spacer = 0.0;', 'float min_spacer = 0.0;'
            + ('\r\n\r\n// SLRR 3.0 physics: caster, for the engine tyre work (not sent as wheel pitch)'
               '\r\nfloat caster_angle = 5.0;\r\nfloat default_caster = 5.0;\r\nfloat old_caster = 0.0;'
               '\r\nfloat max_caster = 10.0;\r\nfloat min_caster = 0.0;' if front else ''))
    if not front:
        return s
    # save version 3 carries caster
    s = rep(s, 'int save_ver = 2;', 'int save_ver = 3;')
    s = rep(s, 'spacer = saveGame.readFloat();\r\n}',
            'spacer = saveGame.readFloat();\r\n}\r\nif (save_ver >= 3)\r\ncaster_angle = saveGame.readFloat();')
    s = rep(s, 'saveGame.write( spacer );\r\n}',
            'saveGame.write( spacer );\r\n}\r\nif (save_ver >= 3)\r\nsaveGame.write( caster_angle );')
    s = rep(s, 'old_spacer = spacer;', 'old_spacer = spacer;\r\nold_caster = caster_angle;')
    s = rep(s, 'm.addItem( "Reset to factory defaults", 0 );',
            'm.addItem( "Caster", 4, caster_angle, min_caster, max_caster, (max_caster-min_caster)/0.5+1, null ).printValue("   %1.1f Degrees");'
            '\r\nm.addItem( "Reset to factory defaults", 0 );')
    s = rep(s, 'spacer = old_spacer;', 'spacer = old_spacer;\r\ncaster_angle = old_caster;')
    s = rep(s, 'if (spacer != old_spacer)\r\nGameLogic.spendTime(5*60);',
            'if (spacer != old_spacer)\r\nGameLogic.spendTime(5*60);\r\nif (caster_angle != old_caster)\r\nGameLogic.spendTime(5*60);')
    s = rep(s, 'spacer = default_spacer;', 'spacer = default_spacer;\r\ncaster_angle = default_caster;')
    s = rep(s, 'm.gadget.osd.findGadget( this, 3 ).setValue( spacer );',
            'm.gadget.osd.findGadget( this, 3 ).setValue( spacer );\r\nm.gadget.osd.findGadget( this, 4 ).setValue( caster_angle );')
    s = rep(s, 'spacer = ((Slider)m.gadget).value;\r\n}',
            'spacer = ((Slider)m.gadget).value;\r\n}else if( m.cmd == 4 ){\r\ncaster_angle = ((Slider)m.gadget).value;\r\n}')
    # tell the engine host the caster, keyed by what it can see of this wheel: the instant
    # centre's x (side*VICx) and the camber roll (side*camber in rad)
    s = rep(s, 'setSuspensionGeometry(whl);', 'setSuspensionGeometry(whl);\r\npmMailbox();')
    s = rep(s, 'public int isTuneable(){',
            '// SLRR 3.0 physics: caster for the SLRR 3.0 engine host, in a 16-entry ring at 0x62A900\r\n'
            '// (memory the game never uses; a game without the host writes there and nothing reads it)\r\n'
            'public void pmMailbox(){\r\nint i = RawEdit.getI( 0x62A908 );\r\ni = i - (i/16)*16;\r\nif (i < 0)\r\ni = 0;\r\n'
            'int a = 0x62A910 + i*16;\r\nRawEdit.setF( a+4, side*camber*DEG2RAD );\r\nRawEdit.setF( a+8, caster_angle );\r\n'
            'RawEdit.setF( a, side*VICx );\r\nRawEdit.setI( 0x62A908, i+1 );\r\n}\r\n\r\npublic int isTuneable(){')
    # accessor for the engine side
    s = rep(s, 'public int isTuneable(){', 'public float getCasterDeg(){\r\nreturn caster_angle;\r\n}\r\n\r\npublic int isTuneable(){')
    return s


def main():
    n = 0
    for d in sorted(os.listdir(ORIG)):
        sd = os.path.join(ORIG, d, 'src')
        if not os.path.isdir(sd):
            continue
        for f in sorted(os.listdir(sd)):
            src = open(os.path.join(sd, f), newline='').read()
            out = fix(src, front='strut' in f)
            os.makedirs(os.path.join(FIXED, d, 'src'), exist_ok=True)
            open(os.path.join(FIXED, d, 'src', f), 'w', newline='').write(out)
            n += 1
    print('wrote', n, 'fixed sources to', os.path.normpath(FIXED))


if __name__ == '__main__':
    main()
