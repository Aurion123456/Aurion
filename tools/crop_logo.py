"""Tighten the Christmas logo framing: crop to content bbox and scale
so the artwork fills ~84% of the 1024 canvas height (was ~68%),
then rewrite the embedded PNG, the Discord copy and the .ico."""
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "Loader" / "assets" / "aurion-logo-white.png"
ICO = ROOT / "Loader" / "assets" / "aurion.ico"
DISCORD = ROOT / "Loader" / "assets" / "logo.png"

im = Image.open(SRC).convert("RGB")
bbox = im.convert("L").point(lambda v: 255 if v > 14 else 0).getbbox()
assert bbox, "empty logo"
pad = int(1024 * 0.02)
x0 = max(0, bbox[0] - pad)
y0 = max(0, bbox[1] - pad)
x1 = min(im.width, bbox[2] + pad)
y1 = min(im.height, bbox[3] + pad)
crop = im.crop((x0, y0, x1, y1))
scale = min(1024 * 0.84 / crop.width, 1024 * 0.84 / crop.height)
nw, nh = max(1, round(crop.width * scale)), max(1, round(crop.height * scale))
resized = crop.resize((nw, nh), Image.LANCZOS)
canvas = Image.new("RGB", (1024, 1024), (0, 0, 0))
canvas.paste(resized, ((1024 - nw) // 2, (1024 - nh) // 2))
canvas.save(SRC)
canvas.save(DISCORD)
canvas.save(ICO, format="ICO", sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print(f"cropped bbox={bbox} -> {nw}x{nh} on 1024 canvas")
