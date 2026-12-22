"""Christmas edition of the Aurion 'A' logo, built from the existing
aurion-logo-white.png artwork (same A geometry): red Santa hat with
white fur band + pompom and a soft red glow. Supersampled x2.
Writes Loader/assets/aurion-logo-white.png (embedded resource 201),
Loader/assets/logo.png (Discord asset upload copy) and regenerates
Loader/assets/aurion.ico (multi-size).
"""
import math
import random
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "Loader" / "assets" / "aurion-logo-white.png"
ICO = ROOT / "Loader" / "assets" / "aurion.ico"
DISCORD = ROOT / "Loader" / "assets" / "logo.png"

SS = 2
S = 1024 * SS
base = Image.open(SRC).convert("RGB").resize((S, S), Image.LANCZOS)


def P(u, v):
    return (u * S, v * S)


def cubic(p0, p1, p2, p3, n=48):
    pts = []
    for i in range(n + 1):
        t = i / n
        mt = 1.0 - t
        x = mt**3 * p0[0] + 3 * mt * mt * t * p1[0] + 3 * mt * t * t * p2[0] + t**3 * p3[0]
        y = mt**3 * p0[1] + 3 * mt * mt * t * p1[1] + 3 * mt * t * t * p2[1] + t**3 * p3[1]
        pts.append((x, y))
    return pts


# Hat body outline: drooping tip at left (toward pompom), peak top-centre,
# right side down to the band, bottom edge back along the band line.
tip = P(0.240, 0.420)
body = [tip]
body += cubic(tip, P(0.280, 0.280), P(0.340, 0.160), P(0.460, 0.105))
body += cubic(P(0.460, 0.105), P(0.565, 0.098), P(0.645, 0.170), P(0.675, 0.275))
body += cubic(P(0.675, 0.275), P(0.690, 0.315), P(0.685, 0.335), P(0.655, 0.345))
body += cubic(P(0.655, 0.345), P(0.520, 0.375), P(0.380, 0.405), P(0.270, 0.430))
body += cubic(P(0.270, 0.430), P(0.255, 0.428), P(0.245, 0.424), tip)

band = cubic(P(0.258, 0.430), P(0.390, 0.405), P(0.535, 0.370), P(0.660, 0.328))
band_w = int(0.050 * S)

# --- backdrop: red glow screened under the A (A luminance as mask) ---
glow = Image.new("RGB", (S, S), (0, 0, 0))
ImageDraw.Draw(glow).polygon(body, fill=(165, 12, 20))
glow = glow.filter(ImageFilter.GaussianBlur(S * 0.014))
canvas = ImageChops.screen(Image.new("RGB", (S, S), (0, 0, 0)), glow)
canvas = Image.composite(base, canvas, base.convert("L"))

draw = ImageDraw.Draw(canvas)

# Hat body + shading.
draw.polygon(body, fill=(200, 22, 32))
shade = cubic(P(0.560, 0.120), P(0.640, 0.180), P(0.670, 0.260), P(0.640, 0.340))
shade += cubic(P(0.640, 0.340), P(0.560, 0.300), P(0.530, 0.220), P(0.560, 0.120))
draw.polygon(shade, fill=(145, 12, 22))
highlight = cubic(P(0.350, 0.210), P(0.380, 0.140), P(0.430, 0.115), P(0.470, 0.120))
highlight += cubic(P(0.470, 0.120), P(0.440, 0.170), P(0.390, 0.230), P(0.350, 0.210))
draw.polygon(highlight, fill=(226, 62, 78))

# Fur band (solid white), then texture strokes clipped to the band mask.
draw.line(band, fill=(246, 246, 249), width=band_w, joint="curve")
mask = Image.new("L", (S, S), 0)
ImageDraw.Draw(mask).line(band, fill=255, width=band_w, joint="curve")
mask_px = mask.load()
rng = random.Random(20261225)
for _ in range(3200):
    x = rng.uniform(0.24 * S, 0.68 * S)
    y = rng.uniform(0.29 * S, 0.46 * S)
    if mask_px[int(x), int(y)] == 0:
        continue
    ln = rng.uniform(0.005 * S, 0.013 * S)
    ang = rng.uniform(-0.45, 0.45)
    tone = rng.choice([(222, 225, 235), (255, 255, 255), (205, 209, 222)])
    draw.line([(x, y), (x + ln * math.cos(ang), y + ln * math.sin(ang))], fill=tone, width=max(2, S // 720))

# Pompom overlapping the band's left end.
cx, cy = P(0.222, 0.462)
r = 0.059 * S
draw.ellipse([cx - r, cy - r, cx + r, cy + r], fill=(246, 246, 249))
draw.ellipse([cx - r * 0.66, cy - r * 0.78, cx + r * 0.28, cy + r * 0.16], fill=(255, 255, 255))
for _ in range(650):
    ang = rng.uniform(0, math.tau)
    rad = r * math.sqrt(rng.random()) * 0.96
    x, y = cx + rad * math.cos(ang), cy + rad * math.sin(ang)
    ln = rng.uniform(0.003 * S, 0.009 * S)
    tang = ang + math.pi / 2 + rng.uniform(-0.35, 0.35)
    tone = rng.choice([(224, 227, 236), (255, 255, 255)])
    draw.line([(x, y), (x + ln * math.cos(tang), y + ln * math.sin(tang))], fill=tone, width=max(2, S // 720))

final = canvas.resize((1024, 1024), Image.LANCZOS)
final.save(SRC)
final.save(DISCORD)
final.save(ICO, format="ICO", sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print(f"wrote {SRC}, {DISCORD}, {ICO}")
