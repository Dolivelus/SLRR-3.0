# Delo's SL 3.0 logo (assets/icon/delo-original.png) polished: a clean sphere edge, a steel bezel with an orange
# line, a gloss, and a chrome italic "3.0" in place of the flat one. Then tools/make_icons.py.
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageChops
import math
S = 4                       # work at 4x of the 400 px source, then scale down
src = Image.open('assets/icon/delo-original.png').convert('RGBA')
W = 400 * S
big = src.resize((W, W), Image.LANCZOS)
cx, cy, r = 199.5 * S, 199.0 * S, 171.0 * S   # the sphere inside the old white rim

# 1. the sphere alone, clean edge
mask = Image.new('L', (W, W), 0)
ImageDraw.Draw(mask).ellipse((cx - r, cy - r, cx + r, cy + r), fill=255)
sphere = Image.new('RGBA', (W, W), (0, 0, 0, 0))
sphere.paste(big, (0, 0), mask)

# 2. paint out the old "3.0": the sphere's own dark grey, as a soft vertical gradient
patch = Image.new('RGBA', (W, W), (0, 0, 0, 0))
pd = ImageDraw.Draw(patch)
y0, y1 = int(312 * S), int(366 * S)
for y in range(y0, y1):
    t = (y - y0) / (y1 - y0)
    c = (int(64 - 12 * t), int(58 - 12 * t), int(56 - 11 * t), 255)
    pd.line((int(120 * S), y, int(280 * S), y), fill=c)
pm = Image.new('L', (W, W), 0)
ImageDraw.Draw(pm).rounded_rectangle((int(132 * S), int(316 * S), int(268 * S), int(362 * S)), radius=12 * S, fill=255)
pm = pm.filter(ImageFilter.GaussianBlur(6 * S))
pm = ImageChops.multiply(pm, mask)
sphere = Image.composite(patch, sphere, pm)

# 3. gloss: a soft light over the top half
gloss = Image.new('L', (W, W), 0)
ImageDraw.Draw(gloss).ellipse((cx - r * 0.80, cy - r * 0.97, cx + r * 0.80, cy - r * 0.05), fill=70)
gloss = gloss.filter(ImageFilter.GaussianBlur(18 * S))
gloss = ImageChops.multiply(gloss, mask)
white = Image.new('RGBA', (W, W), (255, 255, 255, 255))
sphere = Image.composite(white, sphere, gloss)

# 4. the bezel: dark steel ring with a thin orange line inside
out = Image.new('RGBA', (W, W), (0, 0, 0, 0))
od = ImageDraw.Draw(out)
R2 = r + 16 * S
# steel ring, light at the top, dark at the bottom
ring = Image.new('RGBA', (W, W), (0, 0, 0, 0))
rd = ImageDraw.Draw(ring)
for i in range(int(R2), int(r) - 1, -1):
    pass
grad = Image.new('RGBA', (W, W))
gd = ImageDraw.Draw(grad)
for y in range(W):
    t = min(max((y - (cy - R2)) / (2 * R2), 0), 1)
    v = int(205 - 150 * t)
    gd.line((0, y, W, y), fill=(v, v, min(255, v + 6), 255))
rm = Image.new('L', (W, W), 0)
ImageDraw.Draw(rm).ellipse((cx - R2, cy - R2, cx + R2, cy + R2), fill=255)
ImageDraw.Draw(rm).ellipse((cx - r, cy - r, cx + r, cy + r), fill=0)
out.paste(grad, (0, 0), rm)
# dark outer edge
od.ellipse((cx - R2, cy - R2, cx + R2, cy + R2), outline=(20, 18, 18, 255), width=3 * S)
# orange line where ring meets sphere, with a glow
glow = Image.new('RGBA', (W, W), (0, 0, 0, 0))
ImageDraw.Draw(glow).ellipse((cx - r - 2 * S, cy - r - 2 * S, cx + r + 2 * S, cy + r + 2 * S), outline=(255, 140, 0, 255), width=4 * S)
glow_b = glow.filter(ImageFilter.GaussianBlur(5 * S))
out = Image.alpha_composite(out, sphere)
out = Image.alpha_composite(out, glow_b)
out = Image.alpha_composite(out, glow)
# inner shadow at the sphere's edge, for depth
sh = Image.new('L', (W, W), 0)
ImageDraw.Draw(sh).ellipse((cx - r, cy - r, cx + r, cy + r), outline=150, width=14 * S)
sh = sh.filter(ImageFilter.GaussianBlur(10 * S))
sh = ImageChops.multiply(sh, mask)
out = Image.composite(Image.new('RGBA', (W, W), (0, 0, 0, 255)), out, sh.point(lambda v: v // 2))

# 5. the new "3.0": chrome italic, dark outline, orange glow behind
font = ImageFont.truetype('/usr/share/fonts/truetype/google-fonts/ofl/montserrat/Montserrat-Italic[wght].ttf', 50 * S)
try:
    font.set_variation_by_name('ExtraBold Italic')
except Exception:
    pass
text = '3.0'
tb = font.getbbox(text)
tw, th = tb[2] - tb[0], tb[3] - tb[1]
tx, ty = cx - tw / 2 - tb[0] + 6 * S, 334 * S - th / 2 - tb[1]
tm = Image.new('L', (W, W), 0)
ImageDraw.Draw(tm).text((tx, ty), text, font=font, fill=255)
# glow
g = Image.new('RGBA', (W, W), (255, 120, 0, 0))
g.putalpha(tm.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.GaussianBlur(7 * S)).point(lambda v: int(v * 0.85)))
out = Image.alpha_composite(out, g)
# outline
ol = tm.filter(ImageFilter.MaxFilter(13))
olim = Image.new('RGBA', (W, W), (25, 22, 22, 255)); olim.putalpha(ol)
out = Image.alpha_composite(out, olim)
# chrome fill: white at the top, grey band in the middle, light again below
chrome = Image.new('RGBA', (W, W))
cd = ImageDraw.Draw(chrome)
top, bot = ty + tb[1], ty + tb[3]
for y in range(int(top) - 2, int(bot) + 3):
    t = (y - top) / max(1, bot - top)
    if t < 0.48: v = 255 - int(60 * t / 0.48)
    elif t < 0.55: v = 150
    else: v = 170 + int(60 * (t - 0.55) / 0.45)
    cd.line((0, y, W, y), fill=(v, v, min(255, v + 8), 255))
chrome.putalpha(tm)
out = Image.alpha_composite(out, chrome)

# 6. crop to the bezel, square, and save
pad = 4 * S
box = (int(cx - R2 - pad), int(cy - R2 - pad), int(cx + R2 + pad), int(cy + R2 + pad))
out = out.crop(box)
out.resize((1024, 1024), Image.LANCZOS).save('assets/icon/slrr3-1024.png')
out.resize((512, 512), Image.LANCZOS).save('assets/icon/slrr3-512.png')
print('ok', out.size)
