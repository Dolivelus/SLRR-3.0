#!/usr/bin/env python3
"""The program's icon from one picture: assets/icon/slrr3.ico for the Windows exe (16 to 256 px)
and android/res/mipmap-*/ic_launcher.png for the APK (48 to 192 px).

    python3 tools/make_icons.py PICTURE.png

The picture is centred on a transparent square first, so a wide one is not stretched."""
import os, sys
from PIL import Image

here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
src = Image.open(sys.argv[1]).convert('RGBA')
side = max(src.size)
sq = Image.new('RGBA', (side, side), (0, 0, 0, 0))
sq.paste(src, ((side - src.width) // 2, (side - src.height) // 2))

ico = os.path.join(here, 'assets/icon/slrr3.ico')
os.makedirs(os.path.dirname(ico), exist_ok=True)
sq.resize((256, 256), Image.LANCZOS).save(ico, sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
sq.resize((512, 512), Image.LANCZOS).save(os.path.join(here, 'assets/icon/slrr3-512.png'))
for name, px in (('mdpi', 48), ('hdpi', 72), ('xhdpi', 96), ('xxhdpi', 144), ('xxxhdpi', 192)):
    d = os.path.join(here, 'android/res/mipmap-' + name)
    os.makedirs(d, exist_ok=True)
    sq.resize((px, px), Image.LANCZOS).save(os.path.join(d, 'ic_launcher.png'))
print('icons written:', ico, 'and android/res/mipmap-*/ic_launcher.png')
