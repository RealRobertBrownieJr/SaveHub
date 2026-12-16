"""Generates app/icon.jpg: cartoony clipart floppy disk with 'SH' letters."""
from PIL import Image, ImageDraw, ImageFont
import os

S = 1024
im = Image.new("RGB", (S, S), "#FFB74D")
d = ImageDraw.Draw(im)

# background sunburst rays / playful shapes
for i in range(12):
    import math
    a0 = math.radians(i * 30)
    a1 = math.radians(i * 30 + 15)
    cx, cy, R = S // 2, S // 2, 900
    d.polygon([(cx, cy), (cx + R * math.cos(a0), cy + R * math.sin(a0)),
               (cx + R * math.cos(a1), cy + R * math.sin(a1))], fill="#FFC56B")

# sparkles
def star(cx, cy, r, color="#FFF3C4"):
    import math
    pts = []
    for k in range(8):
        ang = math.radians(k * 45 - 90)
        rr = r if k % 2 == 0 else r * 0.38
        pts.append((cx + rr * math.cos(ang), cy + rr * math.sin(ang)))
    d.polygon(pts, fill=color, outline="#1E293B")

star(120, 140, 46)
star(905, 185, 40)
star(890, 860, 36)
star(140, 820, 30)

# shadow under floppy
d.ellipse([(215, 830), (810, 930)], fill="#D98A2B")

# floppy body (slightly tilted look via offsets)
body = [(250, 140), (690, 140), (820, 270), (820, 870), (250, 870)]
outline = "#1E293B"
d.polygon([(x + 18, y + 22) for x, y in body], fill=outline)
d.polygon(body, fill="#2563EB", outline=outline, width=26)
# cut corner accent
d.polygon([(690, 140), (820, 270), (690, 270)], fill="#1D4ED8", outline=outline, width=22)
# body highlight
d.line([(300, 220), (300, 780)], fill="#60A5FA", width=22)
d.line([(340, 190), (360, 190)], fill="#93C5FD", width=16)

# metal shutter
shutter = [(430, 150), (670, 150), (690, 170), (690, 390), (430, 390)]
d.rounded_rectangle([(410, 150), (690, 400)], radius=26, fill="#E2E8F0", outline=outline, width=26)
d.rounded_rectangle([(545, 195), (650, 355)], radius=14, fill="#94A3B8", outline=outline, width=18)
d.rounded_rectangle([(470, 185), (520, 360)], radius=12, fill="#CBD5E1", outline=outline, width=14)

# white label
d.rounded_rectangle([(315, 455), (755, 800)], radius=34, fill="#FFFDF5", outline=outline, width=26)
# colored stripe on label
d.rounded_rectangle([(345, 485), (725, 560)], radius=16, fill="#7DD3FC", outline=outline, width=14)

# label lines (behind the letters)
d.line([(400, 505), (670, 505)], fill="#E2E8F0", width=12)

# SH letters
font_path = r"C:\Windows\Fonts\arialbd.ttf"
font = ImageFont.truetype(font_path, 200)
text = "SH"
bbox = d.textbbox((0, 0), text, font=font, stroke_width=14)
tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
tx = (S - tw) // 2 - bbox[0]
ty = 640 - bbox[1] + (th // 2) - 20
d.text((tx, ty), text, font=font, fill="#1E293B", stroke_width=16, stroke_fill="#1E293B")
d.text((tx - 6, ty - 8), text, font=font, fill="#F97316", stroke_width=10, stroke_fill="#1E293B")

# outline again on body to crisp it
d.line(body + [body[0]], fill=outline, width=26, joint="curve")

im = im.resize((256, 256), Image.LANCZOS)
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "app", "icon.jpg")
im.save(out, "JPEG", quality=95)
print("wrote", os.path.abspath(out))
