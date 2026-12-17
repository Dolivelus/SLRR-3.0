#!/usr/bin/env python3
"""The eight MrSir suspension sources (MrSir_Running_Gear, by MrSir) as the original author laid them out (line for line,
so they compile to the shipped classes byte for byte). Front-left strut 1 is the template;
the others are written as edits of it."""
import os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
ORIG = os.path.join(HERE, '..', 'orig')
base = open(os.path.join(ORIG, 'template_fl1.spec')).read()

def shift(spec, start, by):
    out = []
    for l in spec.splitlines():
        if '\t' in l and l.split('\t', 1)[0].isdigit():
            n, t = l.split('\t', 1)
            n = int(n)
            if n >= start:
                n += by
            out.append('%d\t%s' % (n, t))
        else:
            out.append(l)
    return '\n'.join(out) + '\n'

def front(side, name, cls, vicx):
    s = base.replace('MrSir_FL_strut_1', cls).replace('fl_susp', side.lower() + '_susp')
    s = s.replace('MrSir Front Left Adjustable Strut 1', name).replace('VICx = 1.446;', 'VICx = %s;' % vicx)
    if side == 'FR':
        s = s.replace('side = SD_LEFT;', 'side = SD_RIGHT;')
        s = s.replace('whl.setArm(0.296, 0.294,', 'whl.setArm(0.296, -0.294,')
        s = s.replace('whl.setHub(0.0, -0.077+side*spacer, -0.043, -0.004, 0.071+side*camber*DEG2RAD, 0.407, 0.0+side*toe*DEG2RAD, 0.071, 0.407, 0.0);',
                      'whl.setHub(0.0, 0.077+side*spacer, -0.043, -0.004, -0.071+side*camber*DEG2RAD, 0.407, 0.0-side*toe*DEG2RAD, -0.071, 0.407, 0.0);')
        s = s.replace('new Vector3(-0.124, 0, 0)', 'new Vector3(0.124, 0, 0)').replace('new Vector3(-0.113, 0, 0)', 'new Vector3(0.113, 0, 0)')
    return s

def rear(side, name, cls, vicx):
    s = front('FL', name, cls, vicx).replace('fl_susp', side.lower() + '_susp')
    s = s.replace('VICy = -0.125;', 'VICy = -0.16;').replace('LICy = -0.13;', 'LICy = -0.15;').replace('LICz = 0.8;', 'LICz = -0.65;')
    if side == 'RR':
        s = s.replace('side = SD_LEFT;', 'side = SD_RIGHT;').replace('48\tspacer = 0.0;\n', '')
    s = shift(s, 63, 3)       # updatevariables is three lines longer; all that follows moves down
    if side == 'RL':
        arm = 'whl.setArm(0.42, 0.352, 0.24-0.058, -0.176, 0.904, 0.0, 1.077);'
        hub = 'whl.setHub(-1.0, 0.121, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);'
        p1, p2 = '-0.024-side*spacer', '-0.013-side*spacer'
    else:
        arm = 'whl.setArm(0.42, -0.352, 0.24-0.058, -0.176, -0.904, 0.0, 1.077);'
        hub = 'whl.setHub(-1.0, -0.121, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);'
        p1, p2 = '0.024-side*spacer', '0.013-side*spacer'
    s = re.sub(r'59\twhl\.setArm\(.*\n', '59\t%s\n' % arm, s)
    s = re.sub(r'60\twhl\.setHub\(.*\n', '60\t%s\n' % hub, s)
    s = s.replace('61\tthe_car.setSlotPos(101+i, new Vector3(-0.124, 0, 0), null);', '61\tthe_car.setSlotPos(101+i, new Vector3(%s, 0, 0), null);' % p1)
    s = s.replace('62\tthe_car.setSlotPos(111+i, new Vector3(-0.113, 0, 0), null);',
                  '62\tthe_car.setSlotPos(111+i, new Vector3(%s, 0, 0), null);\n63\tthe_car.setSlotPos(121+i, new Vector3(-1*(side*spacer), 0, 0), null);\n64\tthe_car.setSlotPos(301+i, new Vector3(-1*(side*spacer), 0, 0), null);\n65\tthe_car.setSlotPos(311+i, new Vector3(-1*(side*spacer), 0, 0), null);' % p2)
    s = s.replace('66\tsetRollCenter(whl);', '66\tsetRollCenter(whl);').replace('69\t}}', '69\t}}')
    return s

PARTS = [
    ('FL_susp', 'MrSir_FL_strut_1', front('FL', 'MrSir Front Left Adjustable Strut 1', 'MrSir_FL_strut_1', '1.446')),
    ('FL_susp', 'MrSir_FL_strut_2', front('FL', 'MrSir Front Left Adjustable Strut 2', 'MrSir_FL_strut_2', '2.446')),
    ('FR_susp', 'MrSir_FR_strut_1', front('FR', 'MrSir Front Right Adjustable Strut 1', 'MrSir_FR_strut_1', '1.446')),
    ('FR_susp', 'MrSir_FR_strut_2', front('FR', 'MrSir Front Right Adjustable Strut 2', 'MrSir_FR_strut_2', '2.446')),
    ('RL_susp', 'MrSir_RL_trailingarm_1', rear('RL', 'MrSir Rear Left Trailing-arm 1', 'MrSir_RL_trailingarm_1', '5.18')),
    ('RL_susp', 'MrSir_RL_trailingarm_2', rear('RL', 'MrSir Rear Left Trailing-arm 2', 'MrSir_RL_trailingarm_2', '15.18')),
    ('RR_susp', 'MrSir_RR_trailingarm_1', rear('RR', 'MrSir Rear Right Trailing-arm 1', 'MrSir_RR_trailingarm_1', '5.18')),
    ('RR_susp', 'MrSir_RR_trailingarm_2', rear('RR', 'MrSir Rear Right Trailing-arm 2', 'MrSir_RR_trailingarm_2', '15.18')),
]
if __name__ == '__main__':
    # writes orig/<dir>/src/<class>.java, laid out line for line as shipped
    sys.path.insert(0, HERE)
    import subprocess
    for d, c, s in PARTS:
        os.makedirs(os.path.join(ORIG, d, 'src'), exist_ok=True)
        spec = os.path.join(ORIG, d, c + '.spec')
        open(spec, 'w').write(s)
        subprocess.run([sys.executable, os.path.join(HERE, 'place.py'), spec, os.path.join(ORIG, d, 'src', c + '.java')], check=True)
        os.remove(spec)
        print(d, c)
